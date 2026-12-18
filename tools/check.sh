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
            '' | *[!0-9]*) printf '%s000000\n' "$(date +%s)" ;;
            *) printf '%s\n' $((now_ns / 1000)) ;;
        esac
    fi
}
stage_begin() { stage_name=$1; stage_start=$(now_us); }
stage_end() {
    stage_stop=$(now_us)
    printf 'stage=%s elapsed-ms=%s\n' "$stage_name" \
        $(( (stage_stop - stage_start) / 1000 ))
}
pass() { printf 'pass %s\n' "$1"; }
gate_start=$(now_us)

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-check.XXXXXX")
cleanup() {
    if [ -n "${scratch:-}" ]; then
        rm -rf "$scratch"
    fi
}
trap cleanup EXIT
trap 'cleanup; exit 129' HUP
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

stage_begin public-tree
tools/check-public-tree.sh --index
tools/check-public-tree.sh --history HEAD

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

# The firmware runner is a maintainer tool built on POSIX timers and signals.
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

stage_begin witnesses
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/reset_witness.c \
    -o "$scratch/reset-witness"
"$scratch/reset-witness"

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/video_probe_witness.c \
    -o "$scratch/video-probe-witness"
"$scratch/video-probe-witness"

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/video_frame_witness.c \
    -o "$scratch/video-frame-witness"
"$scratch/video-frame-witness"

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/v810_witness.c \
    -o "$scratch/v810-witness"
"$scratch/v810-witness"

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c tests/data_disc_witness.c \
    -o "$scratch/data-disc-witness"
"$scratch/data-disc-witness"

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc -Itests -Ithird_party/libretro src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c \
    src/pcfx_diagnostic.c src/ovadrive_libretro.c tests/libretro_witness.c \
    -o "$scratch/libretro-witness"
"$scratch/libretro-witness"

# The shipped core is built with -O2, so run the witnesses that way too.
for witness in reset v810 data_disc video_probe video_frame; do
    "$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
        -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c \
        "tests/${witness}_witness.c" \
        -o "$scratch/$witness-witness-optimized"
    "$scratch/$witness-witness-optimized" >"$scratch/optimized.tap" 2>&1 || {
        cat "$scratch/optimized.tap" >&2
        exit 1
    }
done
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
    -Isrc -Itests -Ithird_party/libretro src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c \
    src/pcfx_diagnostic.c src/ovadrive_libretro.c tests/libretro_witness.c \
    -o "$scratch/libretro-witness-optimized"
"$scratch/libretro-witness-optimized" >"$scratch/optimized.tap" 2>&1 || {
    cat "$scratch/optimized.tap" >&2
    exit 1
}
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
king_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="1e46d67543983ab2b356e925766b70aec68c682ba0aaab9c7f85d94f26576d61"'
atn_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="9b5b29129af2e7fb2e54dacea32c27d14505e18d080c9e92a4d9828c0749f8bb"'
other_stop_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="ffc6fb3dd2ebe956e5d847d9618451701cb7d90efefa5f4e9fe3f01d6fd5c480"'
drive_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="5d9cbccc34b14e85e4553b41c693f09bd0540b2d65274fc82a62c834a61bdb30"'
irq_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="34049530c0458c32e56fc30e39dd33b7f488edff93fc9e146efd38614b5aff3c"'
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/firmware-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$fixture_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/authored-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$jump_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/jump-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$sysreg_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/sysreg-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$window_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/window-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$backup_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/backup-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$raster_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/raster-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$select_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/select-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$king_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/king-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$atn_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/atn-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$other_stop_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/other-stop-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$drive_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/drive-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$irq_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/irq-runner"
# The private capture tool is built only by its own harness.
mkdir "$scratch/firmware-controls" "$scratch/firmware-controls-sanitized"
sh tests/firmware_runner.sh "$scratch/firmware-runner" "$scratch/authored-runner" \
    "$scratch/firmware-controls" "$scratch/jump-runner" "$scratch/sysreg-runner" \
    "$scratch/window-runner" "$scratch/backup-runner" "$scratch/raster-runner" \
    "$scratch/select-runner" "$scratch/king-runner" "$scratch/other-stop-runner" \
    "$scratch/drive-runner" "$scratch/irq-runner" "$scratch/atn-runner"
stage_end

# The video probe's authored fixtures, admission cases and per-layer records.
stage_begin video-probe
mkdir "$scratch/video-probe-harness"
sh tests/video_probe.sh "$cc_command" "$clang_command" \
    "$scratch/video-probe-harness"
stage_end

# The private capture's authored fixtures, containment and output files.
stage_begin video-capture
mkdir "$scratch/video-capture-harness"
sh tests/video_capture.sh "$cc_command" "$clang_command" \
    "$scratch/video-capture-harness"
stage_end

# The stock observer links the three machine sources behind the declared query:
# that build needs no BIOS, so it proves the seam on every run. The two v0.3
# debts the seam removes are a quoted .c include and an embedded digest; each
# grep control is proven live on a planted file first.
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
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/stock-observer.c \
    -o "$scratch/stock-observer"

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
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$fixture_identity" \
    -DOVADRIVE_TEST_HIDE_RAM_WORD -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c \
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
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/machine-speed.c \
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
# are invalid so a broken script cannot create a release from any machine.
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
    printf '%s\n' '#!/bin/sh' 'printf "%s\n" "$*" >>"$STUB_LOG"' \
        >"$scratch/publish/gh"
    chmod +x "$scratch/publish/gh"
    export GH="$scratch/publish/gh" STUB_LOG="$scratch/publish/stub.log" \
        GH_TOKEN=invalid GITHUB_REPOSITORY=example.invalid/none \
        GITHUB_SHA=abc123 TAG=v0.0-test

    # publish_case NAME DRY_RUN REF MESSAGE DIRECTORY
    publish_case() {
        rm -f "$STUB_LOG"
        status=0
        got=$(DRY_RUN=$2 GITHUB_REF=$3 sh tools/publish-release.sh "$5") ||
            status=$?
        want=1
        case $4 in publish=dry-run | '') want=0 ;; esac
        if [ "$status" -ne "$want" ] || [ "$got" != "$4" ] ||
            { [ -n "$4" ] && [ -e "$STUB_LOG" ]; }; then
            printf 'Publish control failed: %s (%s)\n' "$1" "$got" >&2
            exit 1
        fi
        pass "publish-$1"
    }
    main=refs/heads/main
    publish_case dry-run true refs/heads/topic publish=dry-run "$good"
    publish_case other-ref false refs/heads/topic publish=refused-ref "$good"
    publish_case empty-dry-run '' "$main" publish=bad-dry-run "$good"
    publish_case odd-dry-run yes "$main" publish=bad-dry-run "$good"
    publish_case main false "$main" '' "$good"
    expected="release create v0.0-test --repo example.invalid/none --target abc123 --draft --prerelease --title Ovadrive v0.0-test --generate-notes $good/$asset $good/$asset.sha256 $good/$asset.evidence.txt"
    [ "$(cat "$STUB_LOG")" = "$expected" ] || {
        printf '%s\n' 'Publish control failed: wrong release command.' >&2
        exit 1
    }

    # publish_defect MESSAGE SHELL-COMMAND, run in a copy of the good set
    publish_defect() {
        bad=$scratch/publish/bad
        rm -rf "$bad"
        cp -R "$good" "$bad"
        (cd "$bad" && eval "$2")
        publish_case "$1" false "$main" "publish=$1" "$bad"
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
)
stage_end
fi

# -Werror does not cover analyzer findings; -analyzer-werror does.
stage_begin analysis
analyze() {
    "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
        -Xanalyzer -analyzer-werror -Xanalyzer -analyzer-output=text \
        -Isrc -Itests -Ithird_party/libretro -o "$scratch/analysis.plist" "$1" \
        >"$scratch/analyzer.log" 2>&1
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
    src/ovadrive_libretro.c tests/reset_witness.c tests/v810_witness.c
    tests/data_disc_witness.c tests/libretro_witness.c tests/video_probe_witness.c
    tests/video_frame_witness.c'
if [ "$posix_runner" = yes ]; then
    analyzed="$analyzed tools/firmware-runner.c tools/machine-speed.c tools/video-probe.c tools/video-capture.c tools/stock-observer.c"
fi
for source in $analyzed; do
    if ! analyze "$source"; then
        cat "$scratch/analyzer.log" >&2
        exit 1
    fi
done
pass analysis
stage_end

stage_begin sanitizers
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/reset_witness.c \
    -o "$scratch/reset-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/reset-witness-sanitized" --quiet \
    >"$scratch/sanitized.tap" 2>&1; then
    cat "$scratch/sanitized.tap" >&2
    exit 1
fi
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/v810_witness.c \
    -o "$scratch/v810-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/v810-witness-sanitized" --quiet \
    >"$scratch/v810-sanitized.tap" 2>&1; then
    cat "$scratch/v810-sanitized.tap" >&2
    exit 1
fi
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/video_probe_witness.c \
    -o "$scratch/video-probe-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/video-probe-witness-sanitized" --quiet \
    >"$scratch/video-probe-sanitized.tap" 2>&1; then
    cat "$scratch/video-probe-sanitized.tap" >&2
    exit 1
fi
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/video_frame_witness.c \
    -o "$scratch/video-frame-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/video-frame-witness-sanitized" --quiet \
    >"$scratch/video-frame-sanitized.tap" 2>&1; then
    cat "$scratch/video-frame-sanitized.tap" >&2
    exit 1
fi
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c \
    tests/data_disc_witness.c \
    -o "$scratch/data-disc-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/data-disc-witness-sanitized" --quiet \
    >"$scratch/data-disc-sanitized.tap" 2>&1; then
    cat "$scratch/data-disc-sanitized.tap" >&2
    exit 1
fi
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc -Itests -Ithird_party/libretro \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c src/ovadrive_libretro.c \
    tests/libretro_witness.c \
    -o "$scratch/libretro-witness-sanitized"
if ! ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 \
    "$scratch/libretro-witness-sanitized" \
    >"$scratch/libretro-sanitized.tap" 2>&1; then
    cat "$scratch/libretro-sanitized.tap" >&2
    exit 1
fi
if [ "$posix_runner" = yes ]; then
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$fixture_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/authored-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$jump_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/jump-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$sysreg_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/sysreg-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$window_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/window-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$backup_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/backup-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$raster_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/raster-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$select_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/select-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$king_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/king-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$atn_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/atn-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$other_stop_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/other-stop-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$drive_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/drive-runner-sanitized"
"$clang_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$irq_identity" \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/irq-runner-sanitized"
ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    sh tests/firmware_runner.sh "$scratch/firmware-runner" \
    "$scratch/authored-runner-sanitized" "$scratch/firmware-controls-sanitized" \
    "$scratch/jump-runner-sanitized" "$scratch/sysreg-runner-sanitized" \
    "$scratch/window-runner-sanitized" "$scratch/backup-runner-sanitized" \
    "$scratch/raster-runner-sanitized" "$scratch/select-runner-sanitized" \
    "$scratch/king-runner-sanitized" "$scratch/other-stop-runner-sanitized" \
    "$scratch/drive-runner-sanitized" "$scratch/irq-runner-sanitized" "$scratch/atn-runner-sanitized"
fi
pass sanitizers
stage_end

gate_stop=$(now_us)
printf 'stage=total elapsed-ms=%s\n' $(( (gate_stop - gate_start) / 1000 ))
printf '%s\n' '# clang-static-analysis=passed asan-ubsan=passed'
