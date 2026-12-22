#!/bin/sh
set -eu
cd "$(git rev-parse --show-toplevel)"

# The fast path is positive-only: the public-tree, version, release-notes,
# shell-syntax and C-syntax families, with no compile, link, sanitizer run or
# planted control. It prints stage timings only; it never calls pass, so the
# recorded pass set in tests/gate-passes.txt is untouched.
#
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

# A failure under set -eu skips stage_end, so name the active stage and the
# total from an EXIT trap instead of leaving a silent non-zero exit.
stage_active=0
stage_total_start=$(now_us)
on_exit() {
    status=$?
    if [ "$status" -ne 0 ] && [ "$stage_active" -eq 1 ]; then
        stage_stop=$(now_us)
        [ "$stage_stop" -ge "$stage_start" ] || stage_stop=$stage_start
        printf 'stage=%s failed elapsed-ms=%s\n' "$stage_name" \
            $(( (stage_stop - stage_start) / 1000 )) >&2
        total_stop=$(now_us)
        [ "$total_stop" -ge "$stage_total_start" ] || total_stop=$stage_total_start
        printf 'stage=total elapsed-ms=%s\n' \
            $(( (total_stop - stage_total_start) / 1000 )) >&2
    fi
    exit "$status"
}
trap on_exit EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

stage_begin public-tree
tools/check-public-tree.sh --index
tools/check-public-tree.sh --history HEAD
sh tools/check-ruleset.sh .github/rulesets/main.json
sh tools/check-ci-required.sh
sh tools/check-release-config.sh
sh tools/check-release-workflow.sh
sh tools/check-archive-name.sh
stage_end

stage_begin version
sh tools/check-version.sh "$PWD"
sh tools/check-version-axis.sh
stage_end

# The positive half of the package determinism witness: two builds agree, the
# members are sorted and epoch-owned, the name carries the version, and the
# capture glob finds the single archive. The planted controls stay in the gate.
stage_begin package-determinism
sh tests/package_determinism_witness.sh --fast
stage_end

stage_begin release-notes
sh tools/check-release-notes.sh "$PWD"
stage_end

stage_begin sh-syntax
for script in $(git ls-files '*.sh') .githooks/pre-commit .githooks/pre-push; do
    sh -n "$script"
done
stage_end

# The version define is validated once, before it reaches the compiler flag,
# exactly as the canonical gate does it.
stage_begin c-syntax
. tools/version.sh
version=$(version_read "$PWD")
version_require "$PWD"
version_define=$(version_define_word "$PWD")
# tools/*.c, tests/installed_preview.c and the four POSIX-only witnesses use
# POSIX headers and APIs; on Windows they are outside the portable syntax
# check, as in the canonical gate. The witnesses are never run on Windows
# because the run stages are posix_runner-gated.
c_skip_posix=0
case $(uname -s) in
    MINGW* | MSYS* | CYGWIN*) c_skip_posix=1 ;;
esac
for source in $(git ls-files '*.c'); do
    if [ "$c_skip_posix" -eq 1 ]; then
        case $source in
            tools/*.c | tests/installed_preview.c | tests/disc_witness.c | \
                tests/core_media_witness.c | tests/boot_witness.c | \
                tests/scsi_witness.c | tests/disc_matrix_witness.c) continue ;;
        esac
    fi
    "${CC:-cc}" -std=c11 -fsyntax-only -Wall -Wextra -Wpedantic -Werror \
        -Isrc -Itests -Ithird_party/libretro "$version_define" "$source"
done
stage_end

stage_stop=$(now_us)
[ "$stage_stop" -ge "$stage_total_start" ] || stage_stop=$stage_total_start
printf 'stage=total elapsed-ms=%s\n' \
    $(( (stage_stop - stage_total_start) / 1000 ))
