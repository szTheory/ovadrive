#!/bin/sh
set -eu
cd "$(git rev-parse --show-toplevel)"

# Stage timing is a host concern: it lives only in this shell gate, never in
# src/ or the machine. now_us prefers a monotonic counter; the date fallback is
# wall clock and is used only where neither monotonic source exists.
now_us() {
    if [ -r /proc/uptime ]; then
        awk '{ printf "%.0f\n", $1 * 1000000 }' /proc/uptime
    elif sysctl -n kern.monotonicclock_usecs >/dev/null 2>&1; then
        sysctl -n kern.monotonicclock_usecs | awk '{ print $1 }'
    else
        now_ns=$(date +%s%N 2>/dev/null || :)
        case $now_ns in
            '' | *[!0-9]*)
                now_s=$(date +%s)
                case $now_s in
                    '' | *[!0-9]*) printf '0\n' ;;
                    *) printf '%s000000\n' "$now_s" ;;
                esac
                ;;
            *) printf '%s\n' $((now_ns / 1000)) ;;
        esac
    fi
}
stage_begin() { stage_name=$1; stage_start=$(now_us); stage_active=1; }
stage_end() {
    stage_stop=$(now_us)
    [ "$stage_stop" -ge "$stage_start" ] || stage_stop=$stage_start
    printf 'stage=%s elapsed-ms=%s\n' "$stage_name" \
        $(( (stage_stop - stage_start) / 1000 ))
    stage_active=0
}
pass() {
    printf 'pass %s\n' "$1"
    printf '%s\n' "$1" >>"$pass_names"
}
gate_start=$(now_us)

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-check.XXXXXX")
pass_names=$scratch/pass-names
: >"$pass_names"
cleanup() {
    if [ -n "${scratch:-}" ]; then
        rm -rf "$scratch"
    fi
}
# set -eu exits before stage_end on a failure, so a failed stage would otherwise
# vanish from the output. Name the active stage and the total from an EXIT trap,
# then remove the scratch directory on every exit, success included.
stage_active=0
on_exit() {
    status=$?
    if [ "$status" -ne 0 ] && [ "$stage_active" -eq 1 ]; then
        stage_stop=$(now_us)
        [ "$stage_stop" -ge "$stage_start" ] || stage_stop=$stage_start
        printf 'stage=%s failed elapsed-ms=%s\n' "$stage_name" \
            $(( (stage_stop - stage_start) / 1000 )) >&2
        gate_stop=$(now_us)
        [ "$gate_stop" -ge "$gate_start" ] || gate_stop=$gate_start
        printf 'stage=total elapsed-ms=%s\n' \
            $(( (gate_stop - gate_start) / 1000 )) >&2
    fi
    cleanup
    exit "$status"
}
trap on_exit EXIT
trap 'cleanup; exit 129' HUP
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

# run_captured FILE COMMAND...: run a witness or harness with its output on
# stdout and capture the TAP and pass names it emits, so the gate can verify
# its own pass set against tests/gate-passes.txt.
run_captured() {
    captured_output=$1
    shift
    captured_status=0
    "$@" >"$captured_output" 2>&1 || captured_status=$?
    cat "$captured_output"
    grep -E '^ok [0-9]+ - ' "$captured_output" |
        sed -E 's/^ok [0-9]+ - //' >>"$pass_names" || :
    grep -E '^pass ' "$captured_output" |
        sed 's/^pass //' >>"$pass_names" || :
    return "$captured_status"
}

# The firmware runner is a maintainer tool built on POSIX timers and signals.
# The compiler guards and the one version source are resolved before the first
# stage, so the fast stage can run the same live checks without a build.
posix_runner=yes
case $(uname -s) in
    MINGW* | MSYS* | CYGWIN*)
        posix_runner=no
        printf '%s\n' '# firmware-runner=skipped, machine-speed=skipped, publish-release=skipped, stock-observer=skipped (require POSIX)'
        ;;
esac

cc_command=${CC:-cc}
clang_command=${CLANG:-clang}
if ! command -v "$cc_command" >/dev/null 2>&1; then
    printf '%s\n' 'The source witnesses require a C11 compiler (cc); install the platform compiler toolchain.' >&2
    exit 1
fi
if ! command -v "$clang_command" >/dev/null 2>&1; then
    printf '%s\n' 'The source witnesses require Clang for static analysis and sanitizers; install Clang or the Xcode command line tools.' >&2
    exit 1
fi

# One tracked version source. Validate the value before it reaches sed or a
# compiler flag, then build the define as one quoted word. OVADRIVE_VERSION
# reaches every build site that compiles a source referencing it.
. tools/version.sh
version=$(version_read "$PWD")
version_require "$PWD"
version_define=$(version_define_word "$PWD")

stage_begin public-tree
tools/check-public-tree.sh --index
tools/check-public-tree.sh --history HEAD
# The tracked branch policy is validated offline, so a weak ruleset fails the
# gate without any GitHub access.
sh tools/check-ruleset.sh .github/rulesets/main.json
pass ruleset-policy
# The apply script is exercised only against a stub gh: create, idempotent
# update, both refusals and the typed drift check, with no live call.
run_captured "$scratch/ruleset-witness.tap" sh tests/ruleset_witness.sh
# The one-required-check invariant is linted offline: a missing need, a
# non-success need, continue-on-error, a missing timeout or a path filter fails.
sh tools/check-ci-required.sh
# The pull-request flow: the title pattern, the push no-op and the exact-head
# auto-merge wiring, with no GitHub access.
run_captured "$scratch/ci-flow.tap" sh tests/ci_flow_witness.sh
# The release-please config is minimal, seeded at 0.5.0 and pinned, validated
# offline so a stray extra-files, a second package or a moving action fails.
sh tools/check-release-config.sh
pass release-config-minimal

# Planted failures: the index check must reject a private path, and pass without.
public_check=$PWD/tools/check-public-tree.sh
(
    # A hook's GIT_DIR or GIT_INDEX_FILE must not leak into the scratch repos.
    # shellcheck disable=SC2046
    unset $(git rev-parse --local-env-vars)
    for private in '' .planning .local; do
        planted=$scratch/public-tree-control${private}
        git init -q "$planted"
        mkdir -p "$planted/${private:-ordinary}"
        : >"$planted/${private:-ordinary}/x"
        git -C "$planted" add -f "${private:-ordinary}/x"
        status=0
        (cd "$planted" && "$public_check" --index) >"$scratch/planted.log" 2>&1 ||
            status=$?
        if [ -z "$private" ]; then
            if [ "$status" -ne 0 ]; then
                cat "$scratch/planted.log" >&2
                exit 1
            fi
            pass public-tree-ordinary
        elif [ "$status" -eq 0 ] ||
            ! grep -Fq 'reserved private path' "$scratch/planted.log"; then
            printf 'The public tree check did not reject %s/x.\n' "$private" >&2
            exit 1
        else
            case $private in
                .planning) pass public-tree-planning-rejected ;;
                .local) pass public-tree-local-rejected ;;
            esac
        fi
    done
)
stage_end

# The cheap live checks run immediately after public-tree, so a syntax, version
# or notes defect fails in seconds. This stage emits only its timing line and
# calls no pass, so the recorded pass set is unchanged; the later version and
# release-notes stages keep their planted controls in place.
stage_begin fast
sh tools/check-version.sh "$PWD"
sh tools/check-release-notes.sh "$PWD"
for script in $(git ls-files '*.sh') .githooks/pre-commit .githooks/pre-push; do
    sh -n "$script"
done
for source in $(git ls-files '*.c'); do
    if [ "$posix_runner" = no ]; then
        # These witnesses use POSIX-only APIs (getpid, ftruncate, opendir,
        # lstat, symlink, mkdtemp, mkstemp) and are never run on Windows
        # because the run stages are posix_runner-gated; they are skipped
        # from the Windows syntax check, not from POSIX.
        case $source in
            tools/*.c | tests/installed_preview.c | tests/disc_witness.c | \
                tests/core_media_witness.c | tests/boot_witness.c | \
                tests/scsi_witness.c | tests/disc_matrix_witness.c) continue ;;
        esac
    fi
    "$cc_command" -std=c11 -fsyntax-only -Wall -Wextra -Wpedantic -Werror \
        -Isrc -Itests -Ithird_party/libretro "$version_define" "$source"
done
# The replay harness and its witness are Python 3 stdlib; compile them without
# writing __pycache__ into the tracked tree.
if command -v python3 >/dev/null 2>&1; then
    PYTHONPYCACHEPREFIX="$scratch/pycache" python3 -m py_compile \
        tools/staged_replay.py tests/staged_replay_witness.py
fi
stage_end

stage_begin hygiene
# Capture hygiene: every rule must reject its planted capture and accept the
# clean or authored case, so a broken rule cannot pass silently. The data-URI
# and base64 literals are split so this script does not trip its own scan.
(
    # A hook's GIT_DIR or GIT_INDEX_FILE must not leak into the scratch repos.
    # shellcheck disable=SC2046
    unset $(git rev-parse --local-env-vars)
    hygiene=$scratch/capture-hygiene
    mkdir -p "$hygiene"
    uri='data:'

    hygiene_repo() {
        git init -q "$hygiene/$1"
        printf '%s' "$hygiene/$1"
    }
    # hygiene_case NAME WANT RULE: run the index check in the prepared repo.
    hygiene_case() {
        case_status=0
        (cd "$hygiene/$1" && "$public_check" --index) >"$scratch/hygiene.log" 2>&1 ||
            case_status=$?
        if [ "$case_status" -ne "$2" ]; then
            cat "$scratch/hygiene.log" >&2
            printf 'The capture hygiene check returned %s for %s, expected %s.\n' \
                "$case_status" "$1" "$2" >&2
            exit 1
        fi
        if [ -n "$3" ] && ! grep -Fq "$3" "$scratch/hygiene.log"; then
            cat "$scratch/hygiene.log" >&2
            printf 'The capture hygiene check did not name the rule for %s.\n' \
                "$1" >&2
            exit 1
        fi
        pass "hygiene-$1"
    }

    repo=$(hygiene_repo staged-image)
    : >"$repo/x.png"
    git -C "$repo" add x.png
    hygiene_case staged-image 1 'capture image'

    repo=$(hygiene_repo staged-avif)
    : >"$repo/x.avif"
    git -C "$repo" add x.avif
    hygiene_case staged-avif 1 'capture image'

    repo=$(hygiene_repo staged-data-uri)
    printf '%s%s%s\n' "$uri" 'image/png;' 'base64,AAAA' >"$repo/x"
    git -C "$repo" add x
    hygiene_case staged-data-uri 1 'inline data-URI'

    repo=$(hygiene_repo staged-base64)
    printf '%s%s%s%0128d\n' "$uri" 'image/png;' 'base64,' 0 >"$repo/x"
    git -C "$repo" add x
    hygiene_case staged-base64 1 'inline data-URI'

    # The preamble length threshold is decided by a non-image preamble, so the
    # image-prefix rule cannot explain either side.
    repo=$(hygiene_repo short-base64)
    printf '%s%s%s%0127d\n' "$uri" 'application/octet-stream;' 'base64,' 0 >"$repo/x"
    git -C "$repo" add x
    hygiene_case short-base64 0 ''

    repo=$(hygiene_repo threshold-base64)
    printf '%s%s%s%0128d\n' "$uri" 'application/octet-stream;' 'base64,' 0 >"$repo/x"
    git -C "$repo" add x
    hygiene_case threshold-base64 1 'inline data-URI'

    # A bare long base64 run with no preamble passes by design.
    repo=$(hygiene_repo bare-base64)
    printf '%0128d\n' 0 >"$repo/x"
    git -C "$repo" add x
    hygiene_case bare-base64 0 ''

    repo=$(hygiene_repo authored-fixture)
    mkdir -p "$repo/tests/fixtures"
    : >"$repo/tests/fixtures/authored-control.ppm"
    git -C "$repo" add tests/fixtures/authored-control.ppm
    hygiene_case authored-fixture 0 ''

    repo=$(hygiene_repo near-miss-fixture)
    mkdir -p "$repo/tests/fixtures"
    : >"$repo/tests/fixtures/other.ppm"
    git -C "$repo" add tests/fixtures/other.ppm
    hygiene_case near-miss-fixture 1 'capture image'

    # A derived record, log, VRAM dump or palette dump is rejected by its name
    # or suffix. Each case gets its own repo so one missing rule cannot be
    # masked. Record and log names match the observer's and release evidence
    # shapes, not every text file.
    for suffix_case in record.txt frame.vram dump.pal stock-run.log \
        stock-observer-record.txt; do
        case_name=$(printf '%s' "$suffix_case" | tr '.' '-')
        repo=$(hygiene_repo "staged-$case_name")
        printf 'derived=1\n' >"$repo/$suffix_case"
        git -C "$repo" add "$suffix_case"
        hygiene_case "staged-$case_name" 1 'capture image'
    done

    # An ordinary tracked text file is not a derived record: the narrowed rule
    # must accept it, so the false positive cannot land silently.
    for ordinary in LICENSE.txt CMakeLists.txt notes.log; do
        case_name=$(printf '%s' "$ordinary" | tr '.' '-')
        repo=$(hygiene_repo "ordinary-$case_name")
        printf 'authored text\n' >"$repo/$ordinary"
        git -C "$repo" add "$ordinary"
        hygiene_case "ordinary-$case_name" 0 ''
    done

    # The legitimate writers and docs carry the record key names and pass:
    # the rule is suffix-only, with no content rule for record keys.
    repo=$(hygiene_repo clean-source-docs)
    mkdir -p "$repo/tools" "$repo/docs"
    printf '%s\n' 'bg0_enabled=1' 'non_black_pixels=0' 'outcome=recorded' \
        >"$repo/tools/stock-observer.c"
    printf '%s\n' 'non_black_pixels' 'nonuniform_pixels' \
        >"$repo/docs/stock-observer.md"
    git -C "$repo" add tools/stock-observer.c docs/stock-observer.md
    hygiene_case clean-source-docs 0 ''

    repo=$(hygiene_repo committed-image)
    : >"$repo/x.png"
    git -C "$repo" add x.png
    git -C "$repo" -c user.name=control -c user.email=control@example.invalid \
        commit -qm 'capture image'
    history_status=0
    (cd "$repo" && "$public_check" --history HEAD) >"$scratch/hygiene.log" 2>&1 ||
        history_status=$?
    if [ "$history_status" -ne 1 ] ||
        ! grep -Fq 'capture image' "$scratch/hygiene.log"; then
        cat "$scratch/hygiene.log" >&2
        printf '%s\n' 'The history check did not reject a committed image.' >&2
        exit 1
    fi
    pass hygiene-history-committed-image

    # Added history also rejects a committed derived record by suffix.
    repo=$(hygiene_repo committed-record)
    printf 'derived=1\n' >"$repo/record.txt"
    git -C "$repo" add record.txt
    git -C "$repo" -c user.name=control -c user.email=control@example.invalid \
        commit -qm 'derived record'
    history_status=0
    (cd "$repo" && "$public_check" --history HEAD) >"$scratch/hygiene.log" 2>&1 ||
        history_status=$?
    if [ "$history_status" -ne 1 ] ||
        ! grep -Fq 'capture image' "$scratch/hygiene.log"; then
        cat "$scratch/hygiene.log" >&2
        printf '%s\n' 'The history check did not reject a committed record.' >&2
        exit 1
    fi
    pass hygiene-history-committed-record
)
stage_end

stage_begin media
# Media hygiene: every rule must reject its planted case with its own
# media-rule= token, and the clean case must pass, so a broken rule cannot pass
# silently. This stage emits only media-control= diagnostics and no pass name,
# so tests/gate-passes.txt stays byte-identical.
(
    # A hook's GIT_DIR or GIT_INDEX_FILE must not leak into the scratch repos.
    # shellcheck disable=SC2046
    unset $(git rev-parse --local-env-vars)
    media_root=$scratch/media
    mkdir -p "$media_root"

    media_repo() {
        git init -q "$media_root/$1"
        printf '%s' "$media_root/$1"
    }
    # media_case NAME WANT TOKEN: run the index check in the prepared repo.
    media_case() {
        media_status=0
        (cd "$media_root/$1" && "$public_check" --index) >"$scratch/media.log" 2>&1 ||
            media_status=$?
        if [ "$media_status" -ne "$2" ]; then
            cat "$scratch/media.log" >&2
            printf 'The media check returned %s for %s, expected %s.\n' \
                "$media_status" "$1" "$2" >&2
            exit 1
        fi
        if [ -n "$3" ] && ! grep -Fq "$3" "$scratch/media.log"; then
            cat "$scratch/media.log" >&2
            printf 'The media check did not name %s for %s.\n' "$3" "$1" >&2
            exit 1
        fi
        printf 'media-control=%s\n' "$1"
    }
    # media_history_case NAME WANT TOKEN: run the added-history check.
    media_history_case() {
        media_status=0
        (cd "$media_root/$1" && "$public_check" --history HEAD) \
            >"$scratch/media.log" 2>&1 || media_status=$?
        if [ "$media_status" -ne "$2" ]; then
            cat "$scratch/media.log" >&2
            printf 'The media history check returned %s for %s, expected %s.\n' \
                "$media_status" "$1" "$2" >&2
            exit 1
        fi
        if [ -n "$3" ] && ! grep -Fq "$3" "$scratch/media.log"; then
            cat "$scratch/media.log" >&2
            printf 'The media history check did not name %s for %s.\n' \
                "$3" "$1" >&2
            exit 1
        fi
        printf 'media-control=%s\n' "$1"
    }

    repo=$(media_repo media-suffix)
    : >"$repo/game.bin"
    git -C "$repo" add game.bin
    media_case media-suffix 1 'media-rule=media-suffix'

    repo=$(media_repo pcfx-rom)
    : >"$repo/pcfx.rom"
    git -C "$repo" add pcfx.rom
    media_case pcfx-rom 1 'media-rule=pcfx-rom'

    # An ordinary tracked text file is not media: the rule must accept it.
    repo=$(media_repo clean-text)
    printf 'authored text\n' >"$repo/notes.md"
    git -C "$repo" add notes.md
    media_case clean-text 0 ''

    # A committed media file fails the added-history scan. The identity is
    # explicit because CI runs this gate with no configured Git identity.
    repo=$(media_repo history-media)
    : >"$repo/game.bin"
    git -C "$repo" add game.bin
    git -C "$repo" -c user.name=media-check \
        -c user.email=media-check@example.invalid commit -qm control
    media_history_case history-media 1 'media-rule=media-suffix'

    # Boot magic is matched only at offset 0.
    repo=$(media_repo boot-magic)
    printf 'OVABOOT1\n' >"$repo/data.txt"
    git -C "$repo" add data.txt
    media_case boot-magic 1 'media-rule=boot-magic'

    # CD001 at 0x8001. The filler is outside the base64 alphabet and the .dat
    # name cannot match media-suffix, so only the cd001 rule can fire, and the
    # blob loop reports it before the later base64 scan.
    repo=$(media_repo cd001)
    {
        head -c 32769 /dev/zero | tr '\0' '-'
        printf 'CD001'
    } >"$repo/blob.dat"
    git -C "$repo" add blob.dat
    media_case cd001 1 'media-rule=cd001'

    # A bare base64 run at the 512-character threshold fails; 511 characters,
    # a pure hex run and a zero-byte file pass. The base64 run carries an
    # uppercase letter so it is not mistaken for a hex digest list.
    repo=$(media_repo base64)
    printf 'A%0511d\n' 0 >"$repo/blob.txt"
    git -C "$repo" add blob.txt
    media_case base64 1 'media-rule=base64'

    repo=$(media_repo short-base64)
    printf '%0511d\n' 0 >"$repo/short.txt"
    git -C "$repo" add short.txt
    media_case short-base64 0 ''

    # MIME-wrapped base64 (76-column line breaks) is still a bare base64 blob:
    # the rule removes CR/LF before applying the 512-character threshold, so a
    # run split across lines cannot evade it. Each line carries a non-hex
    # prefix so the folded run is not mistaken for a hex digest list.
    repo=$(media_repo wrapped-base64)
    for line in 1 2 3 4 5 6 7 8; do
        printf 'QUJD%072d\n' 0
    done >"$repo/blob.txt"
    git -C "$repo" add blob.txt
    media_case wrapped-base64 1 'media-rule=base64'

    repo=$(media_repo hex-digest)
    printf '%064d\n' 0 >"$repo/hex.txt"
    git -C "$repo" add hex.txt
    media_case hex-digest 0 ''

    # Eight 64-character hex digests fold to a 512-character run. A digest
    # list is not base64, so the pure-hex folded run must still pass.
    repo=$(media_repo hex-list)
    for line in 1 2 3 4 5 6 7 8; do
        printf '%064d\n' 0
    done >"$repo/digests.txt"
    git -C "$repo" add digests.txt
    media_case hex-list 0 ''

    repo=$(media_repo empty-file)
    : >"$repo/empty.dat"
    git -C "$repo" add empty.dat
    media_case empty-file 0 ''

    # A 1 MiB text blob fails the large-blob audit; one byte under passes.
    # The filler is newlines, so it carries no long base64 run.
    repo=$(media_repo large-blob)
    yes '' | head -c 1048576 >"$repo/big.txt"
    git -C "$repo" add big.txt
    media_case large-blob 1 'media-rule=large-blob'

    repo=$(media_repo under-large-blob)
    yes '' | head -c 1048575 >"$repo/big.txt"
    git -C "$repo" add big.txt
    media_case under-large-blob 0 ''

    # A NUL in the first 8 KiB is a binary blob.
    repo=$(media_repo binary)
    printf 'text\000more\n' >"$repo/blob.dat"
    git -C "$repo" add blob.dat
    media_case binary 1 'media-rule=binary'

    # A tracked filename containing a space must still have its content
    # scanned: the whole path reaches git cat-file as one argument rather than
    # word-split fragments. The clean a and b files make the split bug resolve
    # silently instead of failing, so this control fails on the old loop.
    repo=$(media_repo space-name)
    printf 'clean\n' >"$repo/a"
    printf 'clean\n' >"$repo/b"
    { printf 'hello world\n'; printf 'x\000y\n'; } >"$repo/a b"
    git -C "$repo" add a b 'a b'
    media_case space-name 1 'media-rule=binary'

    # A tracked UTF-8 filename must reach the content scan unquoted. With the
    # default core.quotePath, git lists the path as a quoted escape and
    # git cat-file fails with an opaque error; the binary payload must report
    # its own media-rule token instead.
    utf8_name=$(printf 'caf\303\251.dat')
    repo=$(media_repo utf8-name)
    printf 'text\000more\n' >"$repo/$utf8_name"
    git -C "$repo" add "$utf8_name"
    media_case utf8-name 1 'media-rule=binary'

    # A clean UTF-8 filename must pass rather than block the gate.
    repo=$(media_repo utf8-clean)
    printf 'authored text\n' >"$repo/$utf8_name"
    git -C "$repo" add "$utf8_name"
    media_case utf8-clean 0 ''

    # An archive name is rejected in index mode.
    repo=$(media_repo archive-suffix)
    printf 'authored stand-in\n' >"$repo/bundle.zip"
    git -C "$repo" add bundle.zip
    media_case archive-suffix 1 'media-rule=archive-suffix'

    # Archive magic with a non-media member: the .dat name avoids the suffix
    # rule, and the tar header's NULs must report archive, never binary.
    repo=$(media_repo archive-magic)
    mkdir -p "$scratch/media-tar"
    printf 'authored notes\n' >"$scratch/media-tar/notes.txt"
    tar -cf "$repo/bundle.dat" -C "$scratch/media-tar" notes.txt
    git -C "$repo" add bundle.dat
    media_case archive-magic 1 'media-rule=archive'

    # A tar member named like media is rejected as an archive member.
    repo=$(media_repo archive-member)
    mkdir -p "$scratch/media-member"
    : >"$scratch/media-member/pcfx.rom"
    tar -cf "$repo/bundle.dat" -C "$scratch/media-member" pcfx.rom
    git -C "$repo" add bundle.dat
    media_case archive-member 1 'media-rule=archive-member'

    # The real vendored header passes; a one-byte mutation fails the digest.
    header_status=0
    "$public_check" --header-digest third_party/libretro/libretro.h \
        >"$scratch/media.log" 2>&1 || header_status=$?
    if [ "$header_status" -ne 0 ]; then
        cat "$scratch/media.log" >&2
        printf '%s\n' 'The real vendored header failed the digest check.' >&2
        exit 1
    fi
    printf '%s\n' 'media-control=header-real'

    cp third_party/libretro/libretro.h "$scratch/media-mutated.h"
    printf 'x' | dd of="$scratch/media-mutated.h" bs=1 seek=0 conv=notrunc 2>/dev/null
    header_status=0
    "$public_check" --header-digest "$scratch/media-mutated.h" \
        >"$scratch/media.log" 2>&1 || header_status=$?
    if [ "$header_status" -ne 1 ] ||
        ! grep -Fq 'media-rule=header-digest' "$scratch/media.log"; then
        cat "$scratch/media.log" >&2
        printf '%s\n' 'The header digest check accepted a mutated header.' >&2
        exit 1
    fi
    printf '%s\n' 'media-control=header-mutated'

    # A mutation staged in the index while the working tree holds the original
    # must fail --index: the check hashes the index blob, not the file on disk.
    repo=$(media_repo header-index)
    mkdir -p "$repo/third_party/libretro"
    cp third_party/libretro/libretro.h "$repo/third_party/libretro/libretro.h"
    printf 'x' | dd of="$repo/third_party/libretro/libretro.h" bs=1 seek=0 \
        conv=notrunc 2>/dev/null
    git -C "$repo" add third_party/libretro/libretro.h
    cp third_party/libretro/libretro.h "$repo/third_party/libretro/libretro.h"
    media_case header-index 1 'media-rule=header-digest'
)
stage_end

stage_begin build
# One object set per compiler and flag flavour. The three core sources are
# compiled once into each set; every binary below links the matching set.
# Identity defines stay on the runner or tool source, never on a core object.
o0_flags='-std=c11 -Wall -Wextra -Wpedantic -Werror -Isrc'
o2_flags="$o0_flags -O2"
san_flags='-std=c11 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -Isrc'
obj=$scratch/objects
mkdir -p "$obj/o0" "$obj/o2" "$obj/san"
# The Windows Clang targets MSVC and cannot see the POSIX headers, so the
# sanitizer objects are built only where the POSIX runner is available. The
# gcc object sets below stay unconditional.
for source in pcfx_machine pcfx_adpcm pcfx_video pcfx_disc ovadrive_media ovadrive_sha256; do
    "$cc_command" $o0_flags -c "src/$source.c" -o "$obj/o0/$source.o"
    "$cc_command" $o2_flags -c "src/$source.c" -o "$obj/o2/$source.o"
    if [ "$posix_runner" = yes ]; then
        "$clang_command" $san_flags -c "src/$source.c" -o "$obj/san/$source.o"
    fi
done
"$cc_command" $o2_flags -c src/pcfx_diagnostic.c -o "$obj/o2/pcfx_diagnostic.o"
"$cc_command" $o2_flags -Itests -Ithird_party/libretro "$version_define" \
    -c src/ovadrive_libretro.c -o "$obj/o2/ovadrive_libretro.o"
if [ "$posix_runner" = yes ]; then
    "$clang_command" $san_flags -c src/pcfx_diagnostic.c -o "$obj/san/pcfx_diagnostic.o"
    "$clang_command" $san_flags -Itests -Ithird_party/libretro "$version_define" \
        -c src/ovadrive_libretro.c -o "$obj/san/ovadrive_libretro.o"
fi
# The core-media witness admits a synthetic 1 MiB zero fixture, so it links a
# core object whose expected digest is that fixture's SHA-256. The production
# object above keeps the published digest.
core_media_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="30e14955ebf1352266dc2ff8067e68104607e750abb9d3b36582b8af909fcb58"'
"$cc_command" $o2_flags -Itests -Ithird_party/libretro "$version_define" \
    "$core_media_identity" -DOVADRIVE_TEST -c src/ovadrive_libretro.c \
    -o "$obj/o2/ovadrive_libretro_test.o"
if [ "$posix_runner" = yes ]; then
    "$clang_command" $san_flags -Itests -Ithird_party/libretro "$version_define" \
        "$core_media_identity" -DOVADRIVE_TEST -c src/ovadrive_libretro.c \
        -o "$obj/san/ovadrive_libretro_test.o"
fi
# Link helpers expand each object path as its own quoted word, so a scratch
# path containing a space survives. The flavour is chosen by the helper, never
# by the compiler's name.
link_o0() {
    link_compiler=$1
    shift
    "$link_compiler" $o0_flags \
        "$obj/o0/pcfx_machine.o" "$obj/o0/pcfx_adpcm.o" \
        "$obj/o0/pcfx_video.o" "$obj/o0/pcfx_disc.o" \
        "$obj/o0/ovadrive_media.o" "$obj/o0/ovadrive_sha256.o" "$@"
}
link_o2() {
    link_compiler=$1
    shift
    "$link_compiler" $o2_flags \
        "$obj/o2/pcfx_machine.o" "$obj/o2/pcfx_adpcm.o" \
        "$obj/o2/pcfx_video.o" "$obj/o2/pcfx_disc.o" \
        "$obj/o2/ovadrive_media.o" "$obj/o2/ovadrive_sha256.o" \
        "$obj/o2/pcfx_diagnostic.o" "$@"
}
link_o2_plain() {
    link_compiler=$1
    shift
    "$link_compiler" $o2_flags \
        "$obj/o2/pcfx_machine.o" "$obj/o2/pcfx_adpcm.o" \
        "$obj/o2/pcfx_video.o" "$obj/o2/pcfx_disc.o" \
        "$obj/o2/ovadrive_media.o" "$obj/o2/ovadrive_sha256.o" "$@"
}
link_san() {
    link_compiler=$1
    shift
    "$link_compiler" $san_flags \
        "$obj/san/pcfx_machine.o" "$obj/san/pcfx_adpcm.o" \
        "$obj/san/pcfx_video.o" "$obj/san/pcfx_disc.o" \
        "$obj/san/ovadrive_media.o" "$obj/san/ovadrive_sha256.o" \
        "$obj/san/pcfx_diagnostic.o" "$@"
}
link_san_plain() {
    link_compiler=$1
    shift
    "$link_compiler" $san_flags \
        "$obj/san/pcfx_machine.o" "$obj/san/pcfx_adpcm.o" \
        "$obj/san/pcfx_video.o" "$obj/san/pcfx_disc.o" \
        "$obj/san/ovadrive_media.o" "$obj/san/ovadrive_sha256.o" "$@"
}
stage_end

# The shared core build is the one five-source compile. Run it into the scratch
# tree and assert the platform core, the generated .info, the diagnostic fixture
# the load line names and the load line itself. It emits no pass name, so the
# recorded pass set is unchanged.
if [ "$posix_runner" = yes ]; then
stage_begin build-core
core_ext=so
case $(uname -s) in
    Darwin) core_ext=dylib ;;
esac
core_log=$scratch/build-core.log
sh tools/build-core.sh "$scratch/core" >"$core_log" 2>&1
cat "$core_log"
if [ ! -f "$scratch/core/ovadrive_libretro.$core_ext" ] ||
    [ ! -f "$scratch/core/ovadrive_libretro.info" ] ||
    [ ! -f "$scratch/core/diagnostic.ovd" ] ||
    ! grep -Fq 'retroarch -L "' "$core_log"; then
    printf '%s\n' 'The build-core stage did not produce the platform core, .info, diagnostic fixture and load line.' >&2
    exit 1
fi
stage_end
fi

# The shipped core is built with -O2, so each witness runs once that way with
# its TAP on stdout. The sanitized pass below runs the same witnesses --quiet.
stage_begin witnesses
# disc and scsi use POSIX-only APIs (symlink, mkdtemp, mkstemp) and are not
# run on Windows; the other witnesses run everywhere.
for witness in reset video_probe video_frame v810 data_disc disc scsi; do
    if [ "$posix_runner" = no ]; then
        case $witness in
            disc | scsi) continue ;;
        esac
    fi
    link_o2 "$cc_command" "tests/${witness}_witness.c" \
        -o "$scratch/$witness-witness"
    run_captured "$scratch/$witness.tap" "$scratch/$witness-witness"
done
link_o2 "$cc_command" -Itests -Ithird_party/libretro "$version_define" \
    "$obj/o2/ovadrive_libretro.o" tests/libretro_witness.c \
    -o "$scratch/libretro-witness"
run_captured "$scratch/libretro.tap" "$scratch/libretro-witness"
if [ "$posix_runner" = yes ]; then
link_o2 "$cc_command" -Itests -Ithird_party/libretro "$version_define" \
    "$core_media_identity" "$obj/o2/ovadrive_libretro_test.o" \
    tests/core_media_witness.c -o "$scratch/core-media-witness"
run_captured "$scratch/core-media.tap" "$scratch/core-media-witness"
fi
stage_end

# The authored OVABOOT1 disc: generate the container into scratch, then boot
# it through the drive/FIFO/DMA path to the loader's BG0 first scene. The
# generator and the witness are POSIX-only, and the image is never committed.
if [ "$posix_runner" = yes ]; then
stage_begin boot
mkdir "$scratch/boot"
"$cc_command" $o0_flags -Itests tools/make-ovaboot1.c \
    -o "$scratch/boot/make-ovaboot1"
"$scratch/boot/make-ovaboot1" "$scratch/boot"
link_o2_plain "$cc_command" tests/boot_witness.c -o "$scratch/boot-witness"
run_captured "$scratch/boot.tap" "$scratch/boot-witness" \
    --container "$scratch/boot/ovaboot1.ovb"
stage_end
fi

# The authored mixed-mode matrix: generate the eleven positive shapes and the
# four in-bounds negative controls into scratch, then admit and read every case.
# The generator writes into $scratch/disc-matrix, never beside its binary, and
# no image is committed.
if [ "$posix_runner" = yes ]; then
stage_begin disc-matrix
"$cc_command" $o0_flags -Itests tools/make-disc-matrix.c \
    -o "$scratch/make-disc-matrix"
"$scratch/make-disc-matrix" "$scratch/disc-matrix"
link_o2_plain "$cc_command" tests/disc_matrix_witness.c \
    -o "$scratch/disc-matrix-witness"
run_captured "$scratch/disc-matrix.tap" "$scratch/disc-matrix-witness" \
    "$scratch/disc-matrix"
stage_end
fi

# The private-run record tool's synthetic control: admit and read the authored
# matrix cues, assert the counts-only six-field record and the failed-read rule.
# The matrix root is the disc-matrix stage's output, never the generator binary.
if [ "$posix_runner" = yes ]; then
stage_begin disc-record
link_o0 "$cc_command" tools/disc-record.c -o "$scratch/disc-record"
run_captured "$scratch/disc-record.tap" \
    sh tests/disc_record_witness.sh "$scratch/disc-record" \
    "$scratch/disc-matrix"
stage_end
fi

# The staged replay harness and bounded evidence driver: run the authored
# OVABOOT1 container end to end (the tracer), then the deadline/overflow bounds
# and the pinned schema. The container is the boot stage's authored output; the
# stage requires python3 and fails with a typed message rather than passing
# silently when it is absent.
if [ "$posix_runner" = yes ]; then
stage_begin replay
if ! command -v python3 >/dev/null 2>&1; then
    printf '%s\n' 'replay=skipped no-python' >&2
    printf '%s\n' 'The replay stage requires python3 (standard library only).' >&2
    exit 1
fi
link_o2_plain "$cc_command" tools/replay-driver.c -o "$scratch/replay-driver"
run_captured "$scratch/replay-tracer.tap" \
    python3 tests/staged_replay_witness.py --driver "$scratch/replay-driver" \
    --ovb "$scratch/boot/ovaboot1.ovb"
run_captured "$scratch/replay-bounds.tap" \
    python3 tests/staged_replay_witness.py --bounds \
    --driver "$scratch/replay-driver"
run_captured "$scratch/replay-schema.tap" \
    python3 tests/staged_replay_witness.py --schema
run_captured "$scratch/replay-classifier.tap" \
    python3 tests/staged_replay_witness.py --classifier
run_captured "$scratch/replay-ledger.tap" \
    python3 tests/staged_replay_witness.py --ledger
run_captured "$scratch/replay-runs.tap" \
    python3 tests/staged_replay_witness.py --runs \
    --driver "$scratch/replay-driver" --ovb "$scratch/boot/ovaboot1.ovb"
run_captured "$scratch/replay-screen.tap" \
    python3 tests/staged_replay_witness.py --screen \
    --driver "$scratch/replay-driver" --ovb "$scratch/boot/ovaboot1.ovb"
run_captured "$scratch/replay-input.tap" \
    python3 tests/staged_replay_witness.py --input \
    --driver "$scratch/replay-driver"
run_captured "$scratch/replay-guard.tap" \
    sh tests/replay_guard_witness.sh "$scratch/replay-driver" \
    "$scratch/boot/ovaboot1.ovb"
stage_end
fi

# The v0.6 replay privacy scan: the planted controls prove each sentinel class
# can fail, then the real private record is scanned when it exists. The real
# scan emits only replay-private-scan=clean or a typed failure and no pass
# name, so the recorded pass set is unchanged.
stage_begin replay-private
run_captured "$scratch/replay-private-control.tap" \
    sh tests/replay_private_scan.sh --control
replay_private_found=0
for replay_private_record in .local/authority/v0.6-replay-*.md; do
    [ -f "$replay_private_record" ] || continue
    replay_private_found=1
    sh tests/replay_private_scan.sh "$replay_private_record"
done
if [ "$replay_private_found" -eq 0 ]; then
    printf '%s\n' 'replay-private-scan=skipped no-record'
fi
stage_end

if [ "$posix_runner" = yes ]; then
stage_begin firmware
# Independently computed SHA-256 of the 1 MiB image in tests/firmware_runner.sh.
fixture_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="5e81aef53485ab4bf82a66b4946445e57e00a86a77ca5c5024ac26d38b4b0110"'
jump_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="b633c60413eff5b331bd15aaaea8a6290122154ff78241935ecafb51888099fe"'
sysreg_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="a6f2ba627cf12473fab9c62e821ac3c715d91cadc26f928c3683603017cf996d"'
window_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="4ba07e288b7e0abb704b0aba43ff9c839dea7dfa27be614af81ab8ac5e3491cf"'
backup_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="bb96f36dc6f1254ccc901d6d817a0cf8e1074af623b6b84507c29aa1f53f1ea4"'
raster_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="3bcc3e05fc104e883cf84aba913e96567fd6c6c50a1beb6cd50eb6ce0781a979"'
select_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="f6c5e46d80b5db45193da180a454631bedf47690ecb65837789e167f2723023c"'
king_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="2db2ff76df7179c7b5af59ecc3e43da7848466e255b17a50b348822e720a908e"'
atn_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="9b5b29129af2e7fb2e54dacea32c27d14505e18d080c9e92a4d9828c0749f8bb"'
other_stop_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="ffc6fb3dd2ebe956e5d847d9618451701cb7d90efefa5f4e9fe3f01d6fd5c480"'
drive_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="5d9cbccc34b14e85e4553b41c693f09bd0540b2d65274fc82a62c834a61bdb30"'
irq_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="34049530c0458c32e56fc30e39dd33b7f488edff93fc9e146efd38614b5aff3c"'
link_o0 "$cc_command" tools/firmware-runner.c -o "$scratch/firmware-runner"
link_o0 "$cc_command" "$fixture_identity" \
    tools/firmware-runner.c -o "$scratch/authored-runner"
link_o0 "$cc_command" "$jump_identity" \
    tools/firmware-runner.c -o "$scratch/jump-runner"
link_o0 "$cc_command" "$sysreg_identity" \
    tools/firmware-runner.c -o "$scratch/sysreg-runner"
link_o0 "$cc_command" "$window_identity" \
    tools/firmware-runner.c -o "$scratch/window-runner"
link_o0 "$cc_command" "$backup_identity" \
    tools/firmware-runner.c -o "$scratch/backup-runner"
link_o0 "$cc_command" "$raster_identity" \
    tools/firmware-runner.c -o "$scratch/raster-runner"
link_o0 "$cc_command" "$select_identity" \
    tools/firmware-runner.c -o "$scratch/select-runner"
link_o0 "$cc_command" "$king_identity" \
    tools/firmware-runner.c -o "$scratch/king-runner"
link_o0 "$cc_command" "$atn_identity" \
    tools/firmware-runner.c -o "$scratch/atn-runner"
link_o0 "$cc_command" "$other_stop_identity" \
    tools/firmware-runner.c -o "$scratch/other-stop-runner"
link_o0 "$cc_command" "$drive_identity" \
    tools/firmware-runner.c -o "$scratch/drive-runner"
link_o0 "$cc_command" "$irq_identity" \
    tools/firmware-runner.c -o "$scratch/irq-runner"
# The private capture tool is built only by its own harness.
mkdir "$scratch/firmware-controls" "$scratch/firmware-controls-sanitized"
run_captured "$scratch/firmware.log" \
    env OVADRIVE_SANITIZED=0 sh tests/firmware_runner.sh "$scratch/firmware-runner" \
    "$scratch/authored-runner" "$scratch/firmware-controls" \
    "$scratch/jump-runner" "$scratch/sysreg-runner" \
    "$scratch/window-runner" "$scratch/backup-runner" "$scratch/raster-runner" \
    "$scratch/select-runner" "$scratch/king-runner" "$scratch/other-stop-runner" \
    "$scratch/drive-runner" "$scratch/irq-runner" "$scratch/atn-runner"
stage_end

# The video probe's authored fixtures, admission cases and per-layer records.
stage_begin video-probe
mkdir "$scratch/video-probe-harness"
run_captured "$scratch/video-probe.log" \
    sh tests/video_probe.sh "$cc_command" "$clang_command" \
    "$scratch/video-probe-harness"
stage_end

# The private capture's authored fixtures, containment and output files.
stage_begin video-capture
mkdir "$scratch/video-capture-harness"
run_captured "$scratch/video-capture.log" \
    sh tests/video_capture.sh "$cc_command" "$clang_command" \
    "$scratch/video-capture-harness"
stage_end

# The retail admission rung, the two-run admission harness and stop rule, the
# planted sentinel in the record, package and notes, and the real-value privacy
# scan's planted controls. The witnesses print their own pass names; the
# sanitized run adds one more below.
stage_begin retail
run_captured "$scratch/retail.log" sh tests/retail_witness.sh
run_captured "$scratch/retail-admit.log" sh tests/retail_admission_witness.sh
run_captured "$scratch/retail-scan.log" sh tests/retail_private_scan.sh --control
stage_end

# The real-value privacy scan runs only where a private authority record
# exists (the maintainer's machine); CI has none. It prints a typed skip when
# no record is present and emits no pass name either way, so
# tests/gate-passes.txt stays byte-identical. Where the record exists, a real
# title, image directory or digest leaking into any tracked file (src/,
# tests/, tools/ or elsewhere) fails the gate.
stage_begin retail-private
retail_private_found=0
for retail_private_record in .planning/phases/*/*-AUTHORITY.md; do
    [ -f "$retail_private_record" ] || continue
    retail_private_found=1
    sh tests/retail_private_scan.sh "$retail_private_record"
done
if [ "$retail_private_found" -eq 0 ]; then
    printf '%s\n' 'retail-private-scan=skipped no-record'
fi
stage_end

# The same admission and sentinel controls under Clang ASan/UBSan.
stage_begin sanitized-retail
run_captured "$scratch/retail-sanitized.log" \
    sh tests/retail_witness.sh --sanitized
pass sanitized-retail
stage_end

# The stock observer harness builds and runs the three machine sources behind
# the declared query; that build needs no BIOS, so the seam is proven on every
# run. The two v0.3 debts the seam removes are a quoted .c include and an
# embedded digest; each grep control is proven live on a planted file first.
stage_begin stock-observer
half=0123456789abcdef0123456789abcdef
printf '%s\n' '#include "planted.c"' >"$scratch/planted-include.c"
printf 'literal=%s%s\n' "$half" "$half" >"$scratch/planted-digest.txt"
grep -qE '#include[[:space:]]*"[^"]*\.c"' "$scratch/planted-include.c" &&
    grep -qE '[0-9a-f]{64}' "$scratch/planted-digest.txt" || {
    printf '%s\n' 'The stock observer static controls did not match their planted copies.' >&2
    exit 1
}
pass stock-observer-planted-controls
! grep -qE '#include[[:space:]]*"[^"]*\.c"' tools/stock-observer.c ||
    {
        printf '%s\n' 'tools/stock-observer.c includes a .c file.' >&2
        exit 1
    }
pass stock-observer-no-c-include
! grep -qE '[0-9a-f]{64}' tools/stock-observer.c || {
    printf '%s\n' 'tools/stock-observer.c embeds a firmware digest-like literal.' >&2
    exit 1
}
pass stock-observer-no-digest

# The stock observer: a skip path, then the real two-cold-boot run when a
# qualified BIOS is configured. Only exit 0 or the skip status 6 is accepted.
mkdir "$scratch/stock-observer-harness"
stock_status=0
sh tests/stock_observer.sh "$cc_command" "$clang_command" \
    "$scratch/stock-observer-harness" || stock_status=$?
if [ "$stock_status" -ne 0 ] && [ "$stock_status" -ne 6 ]; then
    printf 'The stock observer harness failed with status %s.\n' \
        "$stock_status" >&2
    exit 1
fi
if [ "$stock_status" -eq 6 ]; then
    printf '%s\n' 'stock-observer=skipped'
else
    printf '%s\n' 'stock-observer=passed'
fi
stage_end

# A build for real firmware reports whether the RAM word matched, never the word.
stage_begin quiet-runner
link_o0 "$cc_command" "$fixture_identity" -DOVADRIVE_TEST_HIDE_RAM_WORD \
    tools/firmware-runner.c -o "$scratch/quiet-runner"
for quiet_case in 'reached 0x1234 0' 'wrong-result 0x1235 2'; do
    set -- $quiet_case
    quiet_status=0
    "$scratch/quiet-runner" --run "$scratch/firmware-controls/authored image" \
        4 5000 0xffffff08 0x40 "$2" >"$scratch/quiet.log" 2>&1 || quiet_status=$?
    quiet_line="outcome=$1 pc=0xffffff08 stepped-pc=0xffffff04 ram-address=0x00000040 attempts=4"
    if [ "$quiet_status" -ne "$3" ] ||
        ! printf '%s\n' "$quiet_line" | cmp -s - "$scratch/quiet.log"; then
        cat "$scratch/quiet.log" >&2
        exit 1
    fi
    pass "quiet-runner-$1"
done
stage_end

# The speed tool: one good run, then each of its failures.
stage_begin machine-speed
link_o2_plain "$cc_command" tools/machine-speed.c \
    -o "$scratch/machine-speed"
"$scratch/machine-speed" 10 >"$scratch/speed.log"
if ! grep -q '^machine-speed guest-seconds=0.010 ' "$scratch/speed.log"; then
    printf '%s\n' 'The speed tool did not report its run.' >&2
    exit 1
fi
pass machine-speed-good
for planted in 'zero:0:bad-duration:' 'non-numeric:10x:bad-duration:' \
    'too-long:600001:bad-duration:' 'planted-stop:10:guest-stopped:--plant-stop' \
    'planted-idle:10:no-progress:--plant-idle'; do
    speed_name=${planted%%:*}
    rest=${planted#*:}
    duration=${rest%%:*}
    rest=${rest#*:}
    message=${rest%%:*}
    option=${rest#*:}
    if "$scratch/machine-speed" "$duration" ${option:+"$option"} >"$scratch/speed.log" ||
        [ "$(cat "$scratch/speed.log")" != "machine-speed=$message" ]; then
        printf 'The speed tool did not fail as %s.\n' "$message" >&2
        exit 1
    fi
    pass "machine-speed-$speed_name"
done
stage_end

# The release publish step, with a stub in place of gh. The token and repository
# are invalid so a broken script cannot create a release from any machine. The
# stub answers `release view` from STUB_VIEW so the draft-aware path is proven
# without a live release: a draft to fill, a published release to refuse and no
# release to create.
stage_begin publish
(
    good=$scratch/publish/good
    asset=ovadrive-preview-linux-x86_64.tar.gz
    mkdir -p "$good"
    printf '%s\n' 'authored stand-in archive' >"$good/$asset"
    if command -v sha256sum >/dev/null 2>&1; then
        digest=$(sha256sum "$good/$asset")
    else
        digest=$(shasum -a 256 "$good/$asset")
    fi
    digest=${digest%% *}
    printf '%s  %s\n' "$digest" "$asset" >"$good/$asset.sha256"
    printf 'Source revision: abc123\nArchive SHA-256: %s\n' "$digest" \
        >"$good/$asset.evidence.txt"
    # The axis check needs a changelog whose top heading matches VERSION, and a
    # tag that matches it, before any release write.
    printf '## [%s](https://example.invalid) (2026-12-21)\n' "$version" \
        >"$scratch/publish/changelog.md"
    cat >"$scratch/publish/gh" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >>"$STUB_LOG"
if [ "$1" = release ] && [ "$2" = view ]; then
    case ${STUB_VIEW:-absent} in
        draft) printf '%s\n' '{"databaseId":7,"isDraft":true}' ;;
        published) printf '%s\n' '{"databaseId":7,"isDraft":false}' ;;
        *) printf '%s\n' 'release not found' >&2; exit 1 ;;
    esac
fi
exit 0
STUB
    chmod +x "$scratch/publish/gh"
    export GH="$scratch/publish/gh" STUB_LOG="$scratch/publish/stub.log" \
        GH_TOKEN=invalid GITHUB_REPOSITORY=example.invalid/none \
        GITHUB_SHA=abc123 TAG="v$version" \
        CHANGELOG_FILE="$scratch/publish/changelog.md"

    viewline="release view v$version --repo example.invalid/none --json databaseId,isDraft"
    createline="release create v$version --repo example.invalid/none --target abc123 --draft --prerelease --title Ovadrive v$version --notes-file RELEASE-NOTES.md $good/$asset $good/$asset.sha256 $good/$asset.evidence.txt"
    uploadline="release upload v$version $good/$asset $good/$asset.sha256 $good/$asset.evidence.txt --repo example.invalid/none --clobber"
    editline="release edit v$version --repo example.invalid/none --title Ovadrive v$version --notes-file RELEASE-NOTES.md --draft=false --prerelease --latest=false"

    # expect_log NAME EXPECTED: the stub saw exactly the expected commands.
    expect_log() {
        [ "$(cat "$STUB_LOG")" = "$2" ] || {
            printf 'Publish control failed: %s log:\n%s\n' "$1" \
                "$(cat "$STUB_LOG")" >&2
            exit 1
        }
    }

    # publish_case NAME DRY_RUN REF VIEW MESSAGE DIRECTORY [NOTES_FILE]
    publish_case() {
        rm -f "$STUB_LOG"
        : >"$STUB_LOG"
        status=0
        got=$(DRY_RUN=$2 GITHUB_REF=$3 STUB_VIEW=$4 \
            NOTES_FILE=${7:-RELEASE-NOTES.md} \
            sh tools/publish-release.sh "$6") || status=$?
        want=1
        case $5 in publish=dry-run* | '') want=0 ;; esac
        if [ "$status" -ne "$want" ] || [ "$got" != "$5" ]; then
            printf 'Publish control failed: %s (%s)\n' "$1" "$got" >&2
            exit 1
        fi
        pass "publish-$1"
    }
    main=refs/heads/main
    publish_case dry-run true refs/heads/topic draft \
        'publish=dry-run draft=present' "$good"
    expect_log dry-run "$viewline"
    publish_case dry-run-absent true "$main" absent \
        'publish=dry-run draft=absent' "$good"
    expect_log dry-run-absent "$viewline"
    publish_case other-ref false refs/heads/topic absent publish=refused-ref "$good"
    expect_log other-ref ''
    publish_case empty-dry-run '' "$main" absent publish=bad-dry-run "$good"
    expect_log empty-dry-run ''
    publish_case odd-dry-run yes "$main" absent publish=bad-dry-run "$good"
    expect_log odd-dry-run ''
    publish_case main false "$main" absent '' "$good"
    expect_log main "$viewline
$createline"
    publish_case existing-draft false "$main" draft '' "$good"
    expect_log existing-draft "$viewline
$uploadline
$editline"
    publish_case published-refused false "$main" published \
        publish=release-already-published "$good"
    expect_log published-refused "$viewline"
    publish_case draft-absent false "$main" absent '' "$good"
    expect_log draft-absent "$viewline
$createline"

    # A tag that does not match VERSION is refused before any release command.
    rm -f "$STUB_LOG"
    : >"$STUB_LOG"
    axis_status=0
    axis_out=$(TAG=v9.9.9 DRY_RUN=false GITHUB_REF=$main STUB_VIEW=absent \
        sh tools/publish-release.sh "$good" 2>&1) || axis_status=$?
    if [ "$axis_status" -ne 1 ] ||
        ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=tag' ||
        [ -s "$STUB_LOG" ]; then
        printf 'Publish control failed: axis mismatch (%s)\n' "$axis_out" >&2
        exit 1
    fi
    pass publish-axis-refused

    # publish_defect MESSAGE SHELL-COMMAND, run in a copy of the good set. Every
    # asset and notes defect refuses before the release view, so the stub is
    # never called.
    publish_defect() {
        bad=$scratch/publish/bad
        rm -rf "$bad"
        cp -R "$good" "$bad"
        (cd "$bad" && eval "$2")
        publish_case "$1" false "$main" absent "publish=$1" "$bad"
        expect_log "$1" ''
    }
    publish_defect missing-archive "rm $asset"
    publish_defect missing-checksum "rm $asset.sha256"
    publish_defect checksum-names-other-file \
        "printf '%s  other\n' $digest >$asset.sha256"
    publish_defect digest-mismatch "echo altered >>$asset"
    publish_defect missing-evidence "rm $asset.evidence.txt"
    publish_defect evidence-digest-mismatch \
        "printf 'Source revision: abc123\nArchive SHA-256: 0\n' >$asset.evidence.txt"
    publish_defect evidence-revision-mismatch \
        "printf 'Source revision: def456\nArchive SHA-256: $digest\n' >$asset.evidence.txt"
    # A missing notes file refuses with every asset check passing, so the
    # tracked release body cannot be silently replaced by an absent path.
    publish_case missing-notes false "$main" absent publish=missing-notes "$good" \
        "$scratch/publish/absent-notes.md"
    expect_log missing-notes ''
)
stage_end
fi

# -Werror does not cover analyzer findings; -analyzer-werror does. The
# Windows Clang targets MSVC and cannot see the POSIX headers, so the
# analyzer runs only where the POSIX runner is available.
if [ "$posix_runner" = yes ]; then
stage_begin analysis
analyze() {
    source=$1
    shift
    "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
        -Xanalyzer -analyzer-werror -Xanalyzer -analyzer-output=text \
        -Isrc -Itests -Ithird_party/libretro -o "$scratch/analysis.plist" \
        "$@" "$source" >"$scratch/analyzer.log" 2>&1
}

# Planted failure: a null dereference must be rejected.
printf '%s\n' 'int planted(void);' \
    'int planted(void) { int *none = 0; return *none; }' >"$scratch/planted.c"
if analyze "$scratch/planted.c"; then
    printf '%s\n' 'The static analyzer accepted a planted null dereference.' >&2
    exit 1
fi
pass analyzer-planted-control

analyzed='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c
    src/pcfx_disc.c src/ovadrive_media.c src/ovadrive_sha256.c
    src/ovadrive_libretro.c tests/reset_witness.c tests/v810_witness.c
    tests/data_disc_witness.c tests/disc_witness.c tests/libretro_witness.c
    tests/video_probe_witness.c tests/video_frame_witness.c
    tests/scsi_witness.c tests/boot_witness.c tests/core_media_witness.c
    tests/disc_matrix_witness.c'
analyzed="$analyzed tools/firmware-runner.c tools/machine-speed.c tools/video-probe.c tools/video-capture.c tools/stock-observer.c tools/make-ovaboot1.c tools/make-disc-matrix.c tools/disc-record.c tools/replay-driver.c"
for source in $analyzed; do
    case $source in
        src/ovadrive_libretro.c | tests/libretro_witness.c | tests/core_media_witness.c)
            analyze "$source" "$version_define" ||
                { cat "$scratch/analyzer.log" >&2; exit 1; } ;;
        *)
            analyze "$source" ||
                { cat "$scratch/analyzer.log" >&2; exit 1; } ;;
    esac
done
pass analysis
stage_end
fi

# Clang ASan/UBSan is POSIX-only here; see the analyzer gate above.
if [ "$posix_runner" = yes ]; then
stage_begin sanitizers
link_san "$clang_command" tests/reset_witness.c \
    -o "$scratch/reset-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/reset-witness-sanitized" --quiet \
    >"$scratch/sanitized.tap" 2>&1; then
    cat "$scratch/sanitized.tap" >&2
    exit 1
fi
pass sanitized-reset
link_san "$clang_command" tests/v810_witness.c \
    -o "$scratch/v810-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/v810-witness-sanitized" --quiet \
    >"$scratch/v810-sanitized.tap" 2>&1; then
    cat "$scratch/v810-sanitized.tap" >&2
    exit 1
fi
pass sanitized-v810
link_san "$clang_command" tests/video_probe_witness.c \
    -o "$scratch/video-probe-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/video-probe-witness-sanitized" --quiet \
    >"$scratch/video-probe-sanitized.tap" 2>&1; then
    cat "$scratch/video-probe-sanitized.tap" >&2
    exit 1
fi
pass sanitized-video-probe
link_san "$clang_command" tests/video_frame_witness.c \
    -o "$scratch/video-frame-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/video-frame-witness-sanitized" --quiet \
    >"$scratch/video-frame-sanitized.tap" 2>&1; then
    cat "$scratch/video-frame-sanitized.tap" >&2
    exit 1
fi
pass sanitized-video-frame
link_san "$clang_command" tests/data_disc_witness.c \
    -o "$scratch/data-disc-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/data-disc-witness-sanitized" --quiet \
    >"$scratch/data-disc-sanitized.tap" 2>&1; then
    cat "$scratch/data-disc-sanitized.tap" >&2
    exit 1
fi
pass sanitized-data-disc
link_san "$clang_command" tests/disc_witness.c \
    -o "$scratch/disc-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/disc-witness-sanitized" --quiet \
    >"$scratch/disc-sanitized.tap" 2>&1; then
    cat "$scratch/disc-sanitized.tap" >&2
    exit 1
fi
pass sanitized-disc
link_san "$clang_command" tests/scsi_witness.c \
    -o "$scratch/scsi-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/scsi-witness-sanitized" --quiet \
    >"$scratch/scsi-sanitized.tap" 2>&1; then
    cat "$scratch/scsi-sanitized.tap" >&2
    exit 1
fi
pass sanitized-scsi
link_san_plain "$clang_command" tests/boot_witness.c \
    -o "$scratch/boot-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/boot-witness-sanitized" \
    --container "$scratch/boot/ovaboot1.ovb" --quiet \
    >"$scratch/boot-sanitized.tap" 2>&1; then
    cat "$scratch/boot-sanitized.tap" >&2
    exit 1
fi
pass sanitized-boot
link_san_plain "$clang_command" tests/disc_matrix_witness.c \
    -o "$scratch/disc-matrix-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/disc-matrix-witness-sanitized" \
    "$scratch/disc-matrix" --quiet \
    >"$scratch/disc-matrix-sanitized.tap" 2>&1; then
    cat "$scratch/disc-matrix-sanitized.tap" >&2
    exit 1
fi
pass sanitized-disc-matrix
link_san "$clang_command" tools/disc-record.c \
    -o "$scratch/disc-record-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    sh tests/disc_record_witness.sh "$scratch/disc-record-sanitized" \
    "$scratch/disc-matrix" \
    >"$scratch/disc-record-sanitized.tap" 2>&1; then
    cat "$scratch/disc-record-sanitized.tap" >&2
    exit 1
fi
pass sanitized-disc-record
# The bounded evidence driver under ASan/UBSan: the harness runs the sanitized
# driver on the authored container with the private ledger under a unique state
# directory that is removed afterward.
replay_sanitized_state=$PWD/.local/replay/sanitized-$$
rm -rf "$replay_sanitized_state"
link_san_plain "$clang_command" tools/replay-driver.c \
    -o "$scratch/replay-driver-sanitized"
# The authored container is not the authorized disc, so it runs against its own
# conservative floor rather than the tracked real-disc claim.
printf '{"schema":"ovadrive-rung-floor/1","admission":"data-read","boot":"not-attempted","frame":"none","blocker":"boot-not-entered"}\n' \
    >"$scratch/replay-authored-floor.json"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    python3 tools/staged_replay.py \
    --driver "$scratch/replay-driver-sanitized" \
    --ovb "$scratch/boot/ovaboot1.ovb" --frames 1 \
    --floor "$scratch/replay-authored-floor.json" \
    --state-dir "$replay_sanitized_state" \
    >"$scratch/replay-sanitized.tap" 2>&1; then
    cat "$scratch/replay-sanitized.tap" >&2
    rm -rf "$replay_sanitized_state"
    exit 1
fi
rm -rf "$replay_sanitized_state"
pass sanitized-replay
link_san "$clang_command" -Itests -Ithird_party/libretro "$version_define" \
    "$obj/san/ovadrive_libretro.o" tests/libretro_witness.c \
    -o "$scratch/libretro-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/libretro-witness-sanitized" \
    >"$scratch/libretro-sanitized.tap" 2>&1; then
    cat "$scratch/libretro-sanitized.tap" >&2
    exit 1
fi
pass sanitized-libretro
link_san "$clang_command" -Itests -Ithird_party/libretro "$version_define" \
    "$core_media_identity" "$obj/san/ovadrive_libretro_test.o" \
    tests/core_media_witness.c -o "$scratch/core-media-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/core-media-witness-sanitized" --quiet \
    >"$scratch/core-media-sanitized.tap" 2>&1; then
    cat "$scratch/core-media-sanitized.tap" >&2
    exit 1
fi
pass sanitized-core-media
link_san_plain "$clang_command" "$fixture_identity" \
    tools/firmware-runner.c -o "$scratch/authored-runner-sanitized"
link_san_plain "$clang_command" "$jump_identity" \
    tools/firmware-runner.c -o "$scratch/jump-runner-sanitized"
link_san_plain "$clang_command" "$sysreg_identity" \
    tools/firmware-runner.c -o "$scratch/sysreg-runner-sanitized"
link_san_plain "$clang_command" "$window_identity" \
    tools/firmware-runner.c -o "$scratch/window-runner-sanitized"
link_san_plain "$clang_command" "$backup_identity" \
    tools/firmware-runner.c -o "$scratch/backup-runner-sanitized"
link_san_plain "$clang_command" "$raster_identity" \
    tools/firmware-runner.c -o "$scratch/raster-runner-sanitized"
link_san_plain "$clang_command" "$select_identity" \
    tools/firmware-runner.c -o "$scratch/select-runner-sanitized"
link_san_plain "$clang_command" "$king_identity" \
    tools/firmware-runner.c -o "$scratch/king-runner-sanitized"
link_san_plain "$clang_command" "$atn_identity" \
    tools/firmware-runner.c -o "$scratch/atn-runner-sanitized"
link_san_plain "$clang_command" "$other_stop_identity" \
    tools/firmware-runner.c -o "$scratch/other-stop-runner-sanitized"
link_san_plain "$clang_command" "$drive_identity" \
    tools/firmware-runner.c -o "$scratch/drive-runner-sanitized"
link_san_plain "$clang_command" "$irq_identity" \
    tools/firmware-runner.c -o "$scratch/irq-runner-sanitized"
run_captured "$scratch/firmware-sanitized.log" \
    env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
        UBSAN_OPTIONS=halt_on_error=1 OVADRIVE_SANITIZED=1 \
    sh tests/firmware_runner.sh "$scratch/firmware-runner" \
    "$scratch/authored-runner-sanitized" "$scratch/firmware-controls-sanitized" \
    "$scratch/jump-runner-sanitized" "$scratch/sysreg-runner-sanitized" \
    "$scratch/window-runner-sanitized" "$scratch/backup-runner-sanitized" \
    "$scratch/raster-runner-sanitized" "$scratch/select-runner-sanitized" \
    "$scratch/king-runner-sanitized" "$scratch/other-stop-runner-sanitized" \
    "$scratch/drive-runner-sanitized" "$scratch/irq-runner-sanitized" \
    "$scratch/atn-runner-sanitized"
pass sanitizers
stage_end
fi

# One version source, enforced live. The checker runs on the tree, then on two
# scratch copies each carrying one planted wrong value; the build control proves
# the core has no compiled default.
stage_begin version
sh tools/check-version.sh "$PWD" >/dev/null 2>&1 || {
    sh tools/check-version.sh "$PWD" >&2
    exit 1
}
pass version-rules

# version-source-single: the grammar and the define prefix live only in
# tools/version.sh. The guard reads both patterns from that one source, so this
# script carries no copy of either literal.
hits=$(grep -l -F -- "$ovadrive_define_prefix" \
    $(git ls-files --cached --others --exclude-standard '*.sh') 2>/dev/null || :)
[ "$hits" = tools/version.sh ] || {
    printf 'The version define is not single-source: %s\n' "$hits" >&2
    exit 1
}
version_regex_core=$(printf '%s\n' "$ovadrive_version_regex" |
    sed -e 's/^\^//' -e 's/\$$//' -e 's/(.*//')
hits=$(grep -l -F -- "$version_regex_core" \
    $(git ls-files --cached --others --exclude-standard '*.sh') 2>/dev/null || :)
[ "$hits" = tools/version.sh ] || {
    printf 'The version regex is not single-source: %s\n' "$hits" >&2
    exit 1
}
pass version-source-single

# The one version axis: tag, VERSION, the changelog heading and the notes must
# agree. The real tree has no changelog yet, so this is a typed skip before the
# release PR; publish mode requires the heading.
sh tools/check-version-axis.sh
pass version-axis

# version_copy TREE: a fresh scratch copy of the files the rules read.
version_copy() {
    version_copy_tree=$1
    rm -rf "$version_copy_tree"
    mkdir -p "$version_copy_tree"
    cp -R VERSION packaging src tests tools "$version_copy_tree"/
}

# Planted stale literal: one wrong display_version must fail and name the rule.
version_tree=$scratch/version-control
version_copy "$version_tree"
version_injected=$scratch/version-injected
version_copy "$version_injected"
sed 's/@VERSION@/0.0/' packaging/ovadrive_libretro.info.in \
    >"$version_tree/packaging/ovadrive_libretro.info.in"
version_status=0
sh tools/check-version.sh "$version_tree" >"$scratch/version.log" 2>&1 ||
    version_status=$?
if [ "$version_status" -ne 1 ] ||
    ! grep -Fq 'version-rule=info-template' "$scratch/version.log"; then
    cat "$scratch/version.log" >&2
    printf '%s\n' 'The version check accepted a stale display_version.' >&2
    exit 1
fi
pass version-stale-literal

# Planted injected version on an otherwise-clean tree: a slash-and-semicolon
# payload must fail closed with the version-file rule.
printf '%s/;s/.*/pwned/\n' "$version" >"$version_injected/VERSION"
version_status=0
sh tools/check-version.sh "$version_injected" >"$scratch/version-injected.log" 2>&1 ||
    version_status=$?
if [ "$version_status" -ne 1 ] ||
    ! grep -Fq 'version-rule=version-file' "$scratch/version-injected.log"; then
    cat "$scratch/version-injected.log" >&2
    printf '%s\n' 'The version check accepted an injected VERSION.' >&2
    exit 1
fi
pass version-injected-version

# Behavioral control: a core compile without the define must fail at the
# guard, not fall back to a compiled default.
if "$cc_command" $o0_flags -Itests -Ithird_party/libretro \
    -c src/ovadrive_libretro.c -o "$scratch/nodefine.o" \
    >"$scratch/nodefine.log" 2>&1; then
    printf '%s\n' 'The core compiled without OVADRIVE_VERSION.' >&2
    exit 1
fi
grep -Fq 'OVADRIVE_VERSION must be defined' "$scratch/nodefine.log" || {
    cat "$scratch/nodefine.log" >&2
    printf '%s\n' 'The no-define compile failed for an unexpected reason.' >&2
    exit 1
}
pass version-no-define-fails

# Planted compiled default: replacing the guard's #error with a #define must
# fail the core-version rule.
version_core=$scratch/version-core
version_copy "$version_core"
sed 's/#error "OVADRIVE_VERSION must be defined by the build (see VERSION)"/#define OVADRIVE_VERSION "0.1"/' \
    src/ovadrive_libretro.c >"$version_core/src/ovadrive_libretro.c"
version_status=0
sh tools/check-version.sh "$version_core" >"$scratch/version-core.log" 2>&1 ||
    version_status=$?
if [ "$version_status" -ne 1 ] ||
    ! grep -Fq 'version-rule=core-version' "$scratch/version-core.log"; then
    cat "$scratch/version-core.log" >&2
    printf '%s\n' 'The version check accepted a compiled default.' >&2
    exit 1
fi
pass version-core-guard

# Planted installed literal: replacing the macro in the metadata table with a
# quoted literal must fail the installed-version rule.
version_installed=$scratch/version-installed
version_copy "$version_installed"
sed 's/{"display_version", OVADRIVE_VERSION,/{"display_version", "0.1",/' \
    tests/installed_preview.c >"$version_installed/tests/installed_preview.c"
version_status=0
sh tools/check-version.sh "$version_installed" \
    >"$scratch/version-installed.log" 2>&1 || version_status=$?
if [ "$version_status" -ne 1 ] ||
    ! grep -Fq 'version-rule=installed-version' \
        "$scratch/version-installed.log"; then
    cat "$scratch/version-installed.log" >&2
    printf '%s\n' 'The version check accepted a quoted installed version.' >&2
    exit 1
fi
pass version-installed-literal

# Planted missing placeholder: removing @VERSION@ from the shared build must
# fail the package-version rule.
version_package=$scratch/version-package
version_copy "$version_package"
sed 's/@VERSION@//' tools/build-core.sh \
    >"$version_package/tools/build-core.sh"
version_status=0
sh tools/check-version.sh "$version_package" \
    >"$scratch/version-package.log" 2>&1 || version_status=$?
if [ "$version_status" -ne 1 ] ||
    ! grep -Fq 'version-rule=package-version' \
        "$scratch/version-package.log"; then
    cat "$scratch/version-package.log" >&2
    printf '%s\n' 'The version check accepted a missing package placeholder.' >&2
    exit 1
fi
pass version-package-placeholder

# Behavioral control: no compiled default. Build a fresh core and witness with
# a planted define; a compiled literal would report the real value and fail.
# The prefix comes from the one source, so this script carries no copy of it.
planted_define="$ovadrive_define_prefix\"0.0-planted\""
if ! link_o2 "$cc_command" -Itests -Ithird_party/libretro \
    "$planted_define" src/ovadrive_libretro.c tests/libretro_witness.c \
    -o "$scratch/libretro-witness-planted" >"$scratch/planted-build.log" 2>&1; then
    cat "$scratch/planted-build.log" >&2
    exit 1
fi
if ! "$scratch/libretro-witness-planted" >"$scratch/planted-witness.log" 2>&1; then
    cat "$scratch/planted-witness.log" >&2
    exit 1
fi
pass version-planted-define

# The release-flow witness: the config validator and the version axis, each
# with one planted defect per typed rule. Its pass names reach the recorded set.
run_captured "$scratch/release-flow.tap" sh tests/release_flow_witness.sh
stage_end

# The tracked release body states authored content only, names the package
# version and makes no stock-claim phrase. The checker is pure grep and sed, so
# this stage sits outside the POSIX block and runs on Windows too.
stage_begin release-notes
# notes_copy TREE: a fresh scratch copy of the files the rules read.
notes_copy() {
    rm -rf "$1"
    mkdir -p "$1"
    cp RELEASE-NOTES.md VERSION "$1"/
}
notes_tree=$scratch/release-notes
notes_copy "$notes_tree"
sh tools/check-release-notes.sh "$PWD" >/dev/null 2>&1 || {
    sh tools/check-release-notes.sh "$PWD" >&2
    exit 1
}
sh tools/check-release-notes.sh "$notes_tree" >/dev/null 2>&1 || {
    sh tools/check-release-notes.sh "$notes_tree" >&2
    exit 1
}
pass release-notes

# Planted missing file: an empty tree must fail notes-file.
notes_empty=$scratch/release-notes-empty
rm -rf "$notes_empty"
mkdir -p "$notes_empty"
notes_status=0
sh tools/check-release-notes.sh "$notes_empty" >"$scratch/notes.log" 2>&1 ||
    notes_status=$?
if [ "$notes_status" -ne 1 ] ||
    ! grep -Fq 'notes-rule=notes-file' "$scratch/notes.log"; then
    cat "$scratch/notes.log" >&2
    printf '%s\n' 'The notes check accepted a missing notes file.' >&2
    exit 1
fi
pass release-notes-missing-file

# Planted missing authored statement.
notes_copy "$notes_tree"
sed 's/authored content only/authored content/' RELEASE-NOTES.md \
    >"$notes_tree/RELEASE-NOTES.md"
notes_status=0
sh tools/check-release-notes.sh "$notes_tree" >"$scratch/notes.log" 2>&1 ||
    notes_status=$?
if [ "$notes_status" -ne 1 ] ||
    ! grep -Fq 'notes-rule=notes-authored' "$scratch/notes.log"; then
    cat "$scratch/notes.log" >&2
    printf '%s\n' 'The notes check accepted a missing authored statement.' >&2
    exit 1
fi
pass release-notes-missing-authored

# Planted stock claim.
notes_copy "$notes_tree"
printf '\nIncludes stock video of the boot sequence.\n' \
    >>"$notes_tree/RELEASE-NOTES.md"
notes_status=0
sh tools/check-release-notes.sh "$notes_tree" >"$scratch/notes.log" 2>&1 ||
    notes_status=$?
if [ "$notes_status" -ne 1 ] ||
    ! grep -Fq 'notes-rule=notes-stock-claim' "$scratch/notes.log"; then
    cat "$scratch/notes.log" >&2
    printf '%s\n' 'The notes check accepted a stock-claim sentence.' >&2
    exit 1
fi
pass release-notes-stock-claim

# Planted stale version: 0.1 must fail because the body names no earlier
# package version and the rule's leading boundary excludes a preceding letter.
notes_copy "$notes_tree"
printf '0.1\n' >"$notes_tree/VERSION"
notes_status=0
sh tools/check-release-notes.sh "$notes_tree" >"$scratch/notes.log" 2>&1 ||
    notes_status=$?
if [ "$notes_status" -ne 1 ] ||
    ! grep -Fq 'notes-rule=notes-version' "$scratch/notes.log"; then
    cat "$scratch/notes.log" >&2
    printf '%s\n' 'The notes check accepted a stale package version.' >&2
    exit 1
fi
pass release-notes-stale-version
stage_end

# The pass set is the phase's identity contract. Compare the names this run
# emitted against the recorded list so a dropped control or sanitized block
# fails the gate instead of only going stale.
if [ "$posix_runner" = yes ]; then
    gate_fresh=$scratch/gate-passes-fresh.txt
    {
        cat "$pass_names"
        printf '%s\n' 'gate-passes-recorded'
    } | LC_ALL=C sort -u >"$gate_fresh"
    if ! diff tests/gate-passes.txt "$gate_fresh" \
        >"$scratch/gate-passes.diff" 2>&1; then
        printf '%s\n' \
            'The gate pass set differs from tests/gate-passes.txt:' >&2
        cat "$scratch/gate-passes.diff" >&2
        exit 1
    fi
    pass gate-passes-recorded
fi

gate_stop=$(now_us)
[ "$gate_stop" -ge "$gate_start" ] || gate_stop=$gate_start
printf 'stage=total elapsed-ms=%s\n' $(( (gate_stop - gate_start) / 1000 ))
printf '%s\n' '# clang-static-analysis=passed asan-ubsan=passed'
