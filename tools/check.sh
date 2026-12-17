#!/bin/sh
set -eu
cd "$(git rev-parse --show-toplevel)"
tools/check-public-tree.sh --index
tools/check-public-tree.sh --history HEAD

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
        elif [ "$status" -eq 0 ] ||
            ! grep -Fq 'reserved private path' "$scratch/planted.log"; then
            printf 'The public tree check did not reject %s/x.\n' "$private" >&2
            exit 1
        fi
    done
)

# The firmware runner is a maintainer tool built on POSIX timers and signals.
posix_runner=yes
case $(uname -s) in
    MINGW* | MSYS* | CYGWIN*)
        posix_runner=no
        printf '%s\n' '# firmware-runner=skipped (requires POSIX)'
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

"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tests/reset_witness.c \
    -o "$scratch/reset-witness"
"$scratch/reset-witness"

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
for witness in reset v810 data_disc; do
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

if [ "$posix_runner" = yes ]; then
# Independently computed SHA-256 of the 1 MiB image in tests/firmware_runner.sh.
fixture_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="5e81aef53485ab4bf82a66b4946445e57e00a86a77ca5c5024ac26d38b4b0110"'
jump_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="b633c60413eff5b331bd15aaaea8a6290122154ff78241935ecafb51888099fe"'
sysreg_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="a6f2ba627cf12473fab9c62e821ac3c715d91cadc26f928c3683603017cf996d"'
window_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="4ba07e288b7e0abb704b0aba43ff9c839dea7dfa27be614af81ab8ac5e3491cf"'
backup_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="bb96f36dc6f1254ccc901d6d817a0cf8e1074af623b6b84507c29aa1f53f1ea4"'
raster_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="3bcc3e05fc104e883cf84aba913e96567fd6c6c50a1beb6cd50eb6ce0781a979"'
select_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="f6c5e46d80b5db45193da180a454631bedf47690ecb65837789e167f2723023c"'
king_identity='-DOVADRIVE_TEST_FIRMWARE_SHA256="1e46d67543983ab2b356e925766b70aec68c682ba0aaab9c7f85d94f26576d61"'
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
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$other_stop_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c \
    -o "$scratch/other-stop-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$drive_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/drive-runner"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror "$irq_identity" \
    -Isrc src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/firmware-runner.c -o "$scratch/irq-runner"
mkdir "$scratch/firmware-controls" "$scratch/firmware-controls-sanitized"
sh tests/firmware_runner.sh "$scratch/firmware-runner" "$scratch/authored-runner" \
    "$scratch/firmware-controls" "$scratch/jump-runner" "$scratch/sysreg-runner" \
    "$scratch/window-runner" "$scratch/backup-runner" "$scratch/raster-runner" \
    "$scratch/select-runner" "$scratch/king-runner" "$scratch/other-stop-runner" \
    "$scratch/drive-runner" "$scratch/irq-runner"
fi

if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc src/pcfx_machine.c \
    -o "$scratch/pcfx-machine.plist" >"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc src/pcfx_adpcm.c \
    -o "$scratch/pcfx-adpcm.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc src/pcfx_video.c \
    -o "$scratch/pcfx-video.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc tests/reset_witness.c \
    -o "$scratch/reset-witness.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc tests/v810_witness.c \
    -o "$scratch/v810-witness.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc src/pcfx_diagnostic.c \
    -o "$scratch/pcfx-diagnostic.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc tests/data_disc_witness.c \
    -o "$scratch/data-disc-witness.plist" >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc -Ithird_party/libretro \
    src/ovadrive_libretro.c -o "$scratch/ovadrive-libretro.plist" \
    >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-output=plist -Isrc -Itests -Ithird_party/libretro \
    tests/libretro_witness.c -o "$scratch/libretro-witness.plist" \
    >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi

if [ "$posix_runner" = yes ]; then
if ! "$clang_command" --analyze -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Xanalyzer -analyzer-werror -Xanalyzer -analyzer-output=plist -Isrc \
    tools/firmware-runner.c -o "$scratch/firmware-runner.plist" \
    >>"$scratch/analyzer.log" 2>&1; then
    cat "$scratch/analyzer.log" >&2
    exit 1
fi
fi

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
    "$scratch/drive-runner-sanitized" "$scratch/irq-runner-sanitized"
fi
printf '%s\n' '# clang-static-analysis=passed asan-ubsan=passed'
