#!/bin/sh
# Authored video-capture fixtures and exact-output harness. Builds the capture
# tool with each fixture's independently computed digest (the machine is
# unchanged), then proves admission, usage, budget, guest-stop and path
# refusals, and compares a positive PPM and raw capture byte-for-byte against
# independently built expected files. Every capture runs with a scratch root as
# its working directory, so the checkout is never written.
# Usage: tests/video_capture.sh <cc> <clang> <scratch>
set -eu

cc=$1
clang=$2
scratch=$3
sources='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/video-capture.c'
loop_image="$scratch/looping image"
stop_image="$scratch/guest stop image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"
root="$scratch/capture root"
expected_ppm="$scratch/expected black.ppm"
expected_raw="$scratch/expected black.raw"

# Authored instruction stream. Reset is JR -0xf0 to 0xffffff00.
rom_bytes=
rom_word() {
    rom_bytes="$rom_bytes$(printf '\\%03o\\%03o' $(($1 & 255)) $((($1 >> 8) & 255)))"
}
rom_jr_self() { rom_word 0xa800; rom_word 0x0000; }

new_image() {
    image=$1
    dd if=/dev/zero of="$image" bs=1048576 count=1 2>/dev/null
    printf '\377\253\020\377' |
        dd of="$image" bs=1 seek=1048560 conv=notrunc 2>/dev/null
    printf '%b' "$rom_bytes" |
        dd of="$image" bs=1 seek=1048320 conv=notrunc 2>/dev/null
    rom_bytes=
}

# A tight loop, long enough to cross the first raster wrap.
rom_jr_self
new_image "$loop_image"

# The reserved opcode alone stops the guest before any frame.
rom_word 0x6c00
new_image "$stop_image"

cp "$loop_image" "$wrong"
printf '\001' | dd of="$wrong" bs=1 conv=notrunc 2>/dev/null
printf '\000' >"$short"
cp "$loop_image" "$oversized"
printf '\000' >>"$oversized"
mkfifo "$pipe"

digest() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

loop_sha=$(digest "$loop_image")
stop_sha=$(digest "$stop_image")

build() {
    binary=$1
    digest_value=$2
    compiler=$3
    shift 3
    $compiler -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
        $sources -DOVADRIVE_TEST_FIRMWARE_SHA256="\"$digest_value\"" \
        "$@" -o "$binary"
}

loop_tool="$scratch/video-capture-loop"
stop_tool="$scratch/video-capture-stop"
nofollow_tool="$scratch/video-capture-no-nofollow"
escape_tool="$scratch/video-capture-descriptor-escape"
fail_tool="$scratch/video-capture-descriptor-fail"
sanitized_loop="$scratch/video-capture-loop-sanitized"
sanitized_stop="$scratch/video-capture-stop-sanitized"

build "$loop_tool" "$loop_sha" "$cc"
build "$stop_tool" "$stop_sha" "$cc"
build "$nofollow_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_NO_NOFOLLOW
build "$escape_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_DESCRIPTOR_ESCAPE
build "$fail_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_DESCRIPTOR_PATH_FAIL
build "$sanitized_loop" "$loop_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all
build "$sanitized_stop" "$stop_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all

mkdir "$root" "$root/.local"

# Independently built all-black expected files: a P6 header and 512x480x3
# zero bytes; 512x480x4 zero bytes.
{
    printf 'P6\n512 480\n255\n'
    dd if=/dev/zero bs=737280 count=1 2>/dev/null
} >"$expected_ppm"
dd if=/dev/zero of="$expected_raw" bs=983040 count=1 2>/dev/null

# check_in DIRECTORY WANT_STATUS WANT_OUTPUT COMMAND...: exact status, empty
# stderr and exact stdout, with the command run from DIRECTORY.
check_in() {
    directory=$1
    want_status=$2
    want_output=$3
    shift 3
    got_status=0
    (cd "$directory" && "$@") >"$scratch/capture.stdout" \
        2>"$scratch/capture.stderr" || got_status=$?
    if [ "$got_status" -ne "$want_status" ] ||
        [ -s "$scratch/capture.stderr" ] ||
        ! printf '%s\n' "$want_output" | cmp -s - "$scratch/capture.stdout"; then
        printf 'Video capture expected status %s and %s, got status %s\n' \
            "$want_status" "$want_output" "$got_status" >&2
        cat "$scratch/capture.stdout" "$scratch/capture.stderr" >&2
        exit 1
    fi
}

check() {
    check_in "$scratch" "$@"
}

# Admission: the same 1 MiB image by size and SHA-256.
check 0 'outcome=qualified size=1048576' "$loop_tool" --qualify "$loop_image"
check 1 'outcome=rejected-admission reason=missing' "$loop_tool" \
    --qualify "$scratch/missing image"
check 1 'outcome=rejected-admission reason=short' "$loop_tool" --qualify "$short"
check 1 'outcome=rejected-admission reason=oversized' "$loop_tool" \
    --qualify "$oversized"
check 1 'outcome=rejected-admission reason=not-regular' "$loop_tool" \
    --qualify "$pipe"
check 1 'outcome=rejected-admission reason=wrong-identity' "$loop_tool" \
    --qualify "$wrong"

# Usage: argument shape, extension and the attempt/time bounds.
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 0 5000 .local/x.ppm
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 200000001 5000 .local/x.ppm
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 4 0 .local/x.ppm
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 4 120001 .local/x.ppm
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 4 5000
check 5 'outcome=host-error reason=usage' "$loop_tool" --run "$loop_image" 4 5000 .local/x.png

# Containment: accepted only at or under <cwd>/.local. Every other path is a
# path refusal with no file, before the image is read.
check_in "$root" 5 'outcome=host-error reason=path' "$loop_tool" \
    --run "$loop_image" 4 5000 "$root/out.ppm"
check_in "$root" 5 'outcome=host-error reason=path' "$loop_tool" \
    --run "$loop_image" 4 5000 "$scratch/outside.ppm"
check_in "$root" 5 'outcome=host-error reason=path' "$loop_tool" \
    --run "$loop_image" 4 5000 .local/missing/out.ppm
[ ! -e "$root/out.ppm" ] && [ ! -e "$scratch/outside.ppm" ] &&
    [ ! -e "$root/.local/missing/out.ppm" ] || {
    printf '%s\n' 'A refused capture created its output file.' >&2
    exit 1
}

# Planted fallback control: where O_NOFOLLOW is unavailable, the tool refuses
# to write rather than weaken containment, with its own host-error path and no
# file. -DOVADRIVE_TEST_NO_NOFOLLOW makes that build deterministic.
check_in "$root" 5 'outcome=host-error reason=no-nofollow' "$nofollow_tool" \
    --run "$loop_image" 200000 5000 .local/no-nofollow.ppm
[ ! -e "$root/.local/no-nofollow.ppm" ] || {
    printf '%s\n' 'The no-O_NOFOLLOW refusal created its output file.' >&2
    exit 1
}

# Planted post-open containment controls: a descriptor that resolves outside
# <cwd>/.local and a descriptor path that cannot be derived each refuse with the
# host error. The refusal precedes truncation, so a pre-existing file is left
# byte-for-byte intact. The seams only force the branch; the shipped path is
# unchanged.
for control in "escape:$escape_tool" "path-fail:$fail_tool"; do
    control_name=${control%%:*}
    control_tool=${control#*:}
    control_file="$root/.local/$control_name.ppm"
    printf 'keep me\n' >"$control_file"
    check_in "$root" 5 'outcome=host-error reason=host' "$control_tool" \
        --run "$loop_image" 200000 5000 ".local/$control_name.ppm"
    if [ ! -f "$control_file" ] ||
        [ "$(cat "$control_file")" != 'keep me' ]; then
        printf 'The %s refusal changed its output file.\n' "$control_name" >&2
        exit 1
    fi
    rm -f "$control_file"
done

# A positive PPM capture: the first completed frame is an honest black
# 512x480, so the file matches an independently built all-black PPM.
captured_ppm='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=ppm bytes=737295 attempts=119666'
check_in "$root" 0 "$captured_ppm" "$loop_tool" \
    --run "$loop_image" 200000 5000 .local/out.ppm
[ "$(wc -c <"$root/.local/out.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/out.ppm" "$expected_ppm" || {
    printf '%s\n' 'The positive PPM capture did not match the expected file.' >&2
    exit 1
}

# A positive raw capture: four explicit little-endian zero bytes per pixel.
captured_raw='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=raw bytes=983040 attempts=119666'
check_in "$root" 0 "$captured_raw" "$loop_tool" \
    --run "$loop_image" 200000 5000 .local/out.raw
[ "$(wc -c <"$root/.local/out.raw" | tr -d ' ')" -eq 983040 ] &&
    cmp -s "$root/.local/out.raw" "$expected_raw" || {
    printf '%s\n' 'The positive raw capture did not match the expected file.' >&2
    exit 1
}

# A budget below the first frame leaves no file.
check_in "$root" 4 'outcome=budget-exhausted limit=attempts attempts=1000' \
    "$loop_tool" --run "$loop_image" 1000 5000 .local/budget.ppm
[ ! -e "$root/.local/budget.ppm" ] || {
    printf '%s\n' 'A budget-exhausted capture created its output file.' >&2
    exit 1
}

# The runtime limit's attempt count depends on host speed, so only the outcome
# and its limit are compared.
got_status=0
(cd "$root" && "$loop_tool" --run "$loop_image" 200000 1 .local/runtime.ppm) \
    >"$scratch/capture.stdout" 2>"$scratch/capture.stderr" || got_status=$?
if [ "$got_status" -ne 4 ] || [ -s "$scratch/capture.stderr" ] ||
    ! grep -q '^outcome=budget-exhausted limit=runtime attempts=[0-9][0-9]*$' \
        "$scratch/capture.stdout" ||
    [ -e "$root/.local/runtime.ppm" ]; then
    printf '%s\n' 'The capture tool did not exhaust its runtime limit.' >&2
    cat "$scratch/capture.stdout" "$scratch/capture.stderr" >&2
    exit 1
fi

# A guest stop prints the probe's path-free record and creates no file.
check_in "$root" 3 \
    'outcome=guest-stop fault=unsupported-opcode pc=0xffffff00 address=0xffffff00 opcode=0x1b attempts=2' \
    "$stop_tool" --run "$stop_image" 10 5000 .local/stop.ppm
[ ! -e "$root/.local/stop.ppm" ] || {
    printf '%s\n' 'A guest-stop capture created its output file.' >&2
    exit 1
}

# The sanitized builds must produce the same records and files with no report.
asan() {
    env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
        UBSAN_OPTIONS=halt_on_error=1 "$@"
}
check 0 'outcome=qualified size=1048576' asan "$sanitized_loop" \
    --qualify "$loop_image"
check 1 'outcome=rejected-admission reason=wrong-identity' asan \
    "$sanitized_loop" --qualify "$wrong"
check 5 'outcome=host-error reason=usage' asan "$sanitized_loop" \
    --run "$loop_image" 0 5000 .local/x.ppm
check_in "$root" 5 'outcome=host-error reason=path' asan "$sanitized_loop" \
    --run "$loop_image" 4 5000 "$root/out.ppm"
rm -f "$root/.local/out.ppm" "$root/.local/out.raw"
check_in "$root" 0 "$captured_ppm" asan "$sanitized_loop" \
    --run "$loop_image" 200000 5000 .local/out.ppm
cmp -s "$root/.local/out.ppm" "$expected_ppm" || {
    printf '%s\n' 'The sanitized PPM capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_raw" asan "$sanitized_loop" \
    --run "$loop_image" 200000 5000 .local/out.raw
cmp -s "$root/.local/out.raw" "$expected_raw" || {
    printf '%s\n' 'The sanitized raw capture did not match.' >&2
    exit 1
}
check_in "$root" 4 'outcome=budget-exhausted limit=attempts attempts=1000' \
    asan "$sanitized_loop" --run "$loop_image" 1000 5000 .local/budget.ppm
check_in "$root" 3 \
    'outcome=guest-stop fault=unsupported-opcode pc=0xffffff00 address=0xffffff00 opcode=0x1b attempts=2' \
    asan "$sanitized_stop" --run "$stop_image" 10 5000 .local/stop.ppm

printf '%s\n' '# authored video capture admission, bounds, containment and output passed'
