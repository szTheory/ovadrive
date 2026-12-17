#!/bin/sh
# Authored video-probe fixtures and exact-output harness. Builds the probe
# with the computed authored digest (the machine is unchanged), then proves
# admission, the bounded run, the VDC-A positive and the negative control.
# Usage: tests/video_probe.sh <cc> <clang> <scratch>
set -eu

cc=$1
clang=$2
scratch=$3
sources='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/video-probe.c'
positive="$scratch/vdc-a image"
negative="$scratch/uniform image"
stop="$scratch/guest stop image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"

# Reset is JR -0xf0 to 0xffffff00. The handler selects VDC register 5, writes
# the display bits 0x00c0, selects register 2, writes the two distinct
# non-zero halfwords 0x1111 and 0x2222 and loops. The enable event arrives at
# attempt 5; the first line-0 wrap after the writes latches the frame.
dd if=/dev/zero of="$positive" bs=1048576 count=1 2>/dev/null
printf '\377\253\020\377' |
    dd of="$positive" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\005\000\040\364\000\004\040\240\300\000\040\364\004\004\040\240\002\000\040\364\000\004\040\240\021\021\040\364\004\004\040\240\042\042\040\364\004\004\000\250\000\000' |
    dd of="$positive" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# The same path without a control write: register 2 holds two identical
# non-zero halfwords and no layer is enabled.
dd if=/dev/zero of="$negative" bs=1048576 count=1 2>/dev/null
printf '\377\253\020\377' |
    dd of="$negative" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\002\000\040\364\000\004\040\240\021\021\040\364\004\004\040\240\021\021\040\364\004\004\000\250\000\000' |
    dd of="$negative" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset, then the reserved opcode 0x6c00 at the handler, which stops.
dd if=/dev/zero of="$stop" bs=1048576 count=1 2>/dev/null
printf '\377\253\020\377' |
    dd of="$stop" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\000\154' |
    dd of="$stop" bs=1 seek=1048320 conv=notrunc 2>/dev/null

cp "$positive" "$wrong"
printf '\001' | dd of="$wrong" bs=1 conv=notrunc 2>/dev/null
printf '\000' >"$short"
cp "$positive" "$oversized"
printf '\000' >>"$oversized"
mkfifo "$pipe"

digest() {
    sha256sum "$1" 2>/dev/null | cut -d' ' -f1 ||
        shasum -a 256 "$1" | cut -d' ' -f1
}

positive_sha=$(digest "$positive")
negative_sha=$(digest "$negative")
stop_sha=$(digest "$stop")

build() {
    binary=$1
    digest_value=$2
    compiler=$3
    shift 3
    $compiler -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
        $sources -DOVADRIVE_TEST_FIRMWARE_SHA256="\"$digest_value\"" \
        "$@" -o "$binary"
}

production="$scratch/video-probe-production"
authored="$scratch/video-probe-authored"
negative_probe="$scratch/video-probe-negative"
stop_probe="$scratch/video-probe-stop"
sanitized="$scratch/video-probe-sanitized"
sanitized_negative="$scratch/video-probe-sanitized-negative"

build "$production" "unused" "$cc"
build "$authored" "$positive_sha" "$cc"
build "$negative_probe" "$negative_sha" "$cc"
build "$stop_probe" "$stop_sha" "$cc"
build "$sanitized" "$positive_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all
build "$sanitized_negative" "$negative_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all

check() {
    want_status=$1
    want_output=$2
    shift 2
    got_status=0
    "$@" >"$scratch/probe.stdout" 2>"$scratch/probe.stderr" || got_status=$?
    if [ "$got_status" -ne "$want_status" ] ||
        [ -s "$scratch/probe.stderr" ] ||
        ! printf '%s\n' "$want_output" | cmp -s - "$scratch/probe.stdout"; then
        printf 'Video probe expected status %s and %s, got status %s\n' \
            "$want_status" "$want_output" "$got_status" >&2
        cat "$scratch/probe.stdout" "$scratch/probe.stderr" >&2
        exit 1
    fi
}

check 0 'outcome=qualified size=1048576' "$authored" --qualify "$positive"
check 1 'outcome=rejected-admission reason=missing' "$authored" --qualify "$scratch/missing image"
check 1 'outcome=rejected-admission reason=short' "$authored" --qualify "$short"
check 1 'outcome=rejected-admission reason=oversized' "$authored" --qualify "$oversized"
check 1 'outcome=rejected-admission reason=not-regular' "$authored" --qualify "$pipe"
check 1 'outcome=rejected-admission reason=wrong-identity' "$authored" --qualify "$wrong"
check 1 'outcome=rejected-admission reason=wrong-identity' "$production" \
    --run "$positive" 4 5000
check 5 'outcome=host-error reason=usage' "$authored" --run "$positive" 0 5000
check 5 'outcome=host-error reason=usage' "$authored" --run "$positive" 200000001 5000
check 5 'outcome=host-error reason=usage' "$authored" --run "$positive" 4 120001
check 5 'outcome=host-error reason=usage' "$authored"

reached='event=video-enable attempt=5 pc=0xffffff0c layer=vdc-a
frame=non-uniform attempt=119673 pc=0xffffff28 layer=vdc-a
counts=vdc-a=2/1 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=1 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=vdc-a'
check 0 "$reached" "$authored" --run "$positive" 200000 5000
check 0 "$reached" "$authored" --run "$positive" 200000 5000

budget='counts=vdc-a=0/0 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=budget-exhausted limit=attempts pc=0xffffff18 attempts=5000'
check 4 "$budget" "$negative_probe" --run "$negative" 5000 5000

check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff00 address=0xffffff00 opcode=0x1b attempts=2' \
    "$stop_probe" --run "$stop" 10 5000

echo "$positive_sha" >"$scratch/positive.sha256"
echo "$negative_sha" >"$scratch/negative.sha256"
echo "$stop_sha" >"$scratch/stop.sha256"

# The sanitized build must produce the same records with no sanitizer report.
check 0 "$reached" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized" --run "$positive" 200000 5000
check 4 "$budget" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized_negative" \
    --run "$negative" 5000 5000

printf '%s\n' '# authored video probe admission and bounded observation passed'
