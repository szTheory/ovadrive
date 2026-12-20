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
# One count per case the harness runs, including the cold-boot, runtime-limit
# and liveness blocks that bypass the shared check helper, so the gate's pass
# set changes if a case is dropped.
cases=0
# The three core sources are compiled once per flavour and reused by every
# fixture build below; only the tool source carries the per-fixture digest.
o2_objects="$scratch/objects-o2"
san_objects="$scratch/objects-san"
mkdir -p "$o2_objects" "$san_objects"
for source in pcfx_machine pcfx_adpcm pcfx_video pcfx_disc ovadrive_sha256; do
    $cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
        -c "src/$source.c" -o "$o2_objects/$source.o"
    $clang -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -fno-omit-frame-pointer -Isrc -c "src/$source.c" \
        -o "$san_objects/$source.o"
done
loop_image="$scratch/looping image"
vce_image="$scratch/vce image"
toggle_image="$scratch/vce toggle image"
bg0_image="$scratch/bg0 image"
bg0_off_image="$scratch/bg0 off image"
bg0_mode5_image="$scratch/bg0 mode5 image"
bg0_wrong_palette_image="$scratch/bg0 wrong palette image"
swapped_image="$scratch/bg0 swapped image"
vce_disabled_image="$scratch/vce disabled image"
stop_image="$scratch/guest stop image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"
root="$scratch/capture root"
expected_ppm="$scratch/expected black.ppm"
expected_raw="$scratch/expected black.raw"
expected_vce_ppm="$scratch/expected vce.ppm"
expected_palette_ppm="$scratch/expected palette.ppm"

# Authored instruction stream. Reset is JR -0xf0 to 0xffffff00.
rom_bytes=
rom_word() {
    rom_bytes="$rom_bytes$(printf '\\%03o\\%03o' $(($1 & 255)) $((($1 >> 8) & 255)))"
}
rom_movea() { rom_word $((0xa000 | ($1 << 5))); rom_word $2; }
rom_out_h() { rom_word $((0xf400 | ($1 << 5))); rom_word $2; }
# rom_write PORT VALUE: MOVEA imm16, r0, r1 then OUT.H r1, PORT.
rom_write() { rom_movea 1 "$2"; rom_out_h 1 "$1"; }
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

# The same 1 MiB image, but the reset vector jumps to code at 0xffff8000 so the
# write program can be longer than 0x100 bytes: JR -0x7ff0 (halfwords 0xabff and
# 0x8010) at file offset 0xfffffff0, program at file offset 0xffff8000.
new_bg0_image() {
    image=$1
    dd if=/dev/zero of="$image" bs=1048576 count=1 2>/dev/null
    printf '\377\253\020\200' |
        dd of="$image" bs=1 seek=1048560 conv=notrunc 2>/dev/null
    printf '%b' "$rom_bytes" |
        dd of="$image" bs=1 seek=1015808 conv=notrunc 2>/dev/null
    rom_bytes=
}

# A tight loop, long enough to cross the first raster wrap.
rom_jr_self
new_image "$loop_image"

# The authored VCE fixture: picture mode 0x0300 (VDC background and sprite
# layers), palette write offset 0 and entry 0 = 0x8088, all before the first
# wrap. It is the positive control for both --run and --run-vce.
rom_write 0x0300 0x0000
rom_write 0x0304 0x0300
rom_write 0x0300 0x0001
rom_write 0x0304 0x0000
rom_write 0x0300 0x0002
rom_write 0x0304 0x8088
rom_jr_self
new_image "$vce_image"

# The authored toggle fixture names the layer bits and then clears them again,
# both before the first wrap. --run-vce must not write the frame composed
# without a layer: it keeps waiting, exhausts the attempt budget and writes no
# file.
rom_write 0x0300 0x0000
rom_write 0x0304 0x0300
rom_write 0x0300 0x0000
rom_write 0x0304 0x0000
rom_jr_self
new_image "$toggle_image"

# The authored video-disabled fixture writes palette entry 0 = 0x8088 exactly as
# the VCE fixture does, but the final picture-mode value is 0x0000. No layer bit
# is ever enabled, so the composed frame is the all-zero no-layer backdrop even
# though the palette holds a colour.
rom_write 0x0300 0x0000
rom_write 0x0304 0x0000
rom_write 0x0300 0x0001
rom_write 0x0304 0x0000
rom_write 0x0300 0x0002
rom_write 0x0304 0x8088
rom_jr_self
new_image "$vce_disabled_image"

# The authored BG0 fixture sets every gate the reference's fast path requires:
# KING memory holds one mode-2 4bpp BAT entry (palette bank 1, tile 0) and a tile
# of sixteen halfwords of pixel index 1; the bases, priority, program control,
# scroll mode, background mode, size, scroll offsets and microprogram are
# written before the first raster wrap. The palette entry 17 word is the one
# argument, so the correct and wrong-palette fixtures share this program. The
# two images differ only in the final VCE picture-mode write: 0x0500 enables VDC
# background and BG0, 0x0100 leaves only the VDC background set, so BG0 is
# enabled in one and cleared in the other.
bg0_sequence_palette() {
    # KING write address 0x4000 with a +1 halfword step (bits 18 to 27).
    rom_write 0x0600 0x000d
    rom_write 0x0604 0x4000
    rom_write 0x0606 0x0004
    # One BAT halfword: palette bank 1, tile 0.
    rom_write 0x0600 0x000e
    rom_write 0x0604 0x1000
    # KING write address 0x8000, still stepping forward one halfword.
    rom_write 0x0600 0x000d
    rom_write 0x0604 0x8000
    rom_write 0x0606 0x0004
    # Tile 0: sixteen halfwords, every 4-bit pixel index 1.
    rom_write 0x0600 0x000e
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    rom_write 0x0604 0x1111
    # BG0 BAT base 0x10, CG base 0x20, matching sub bases, draw priority 1,
    # microprogram control on, endless scroll, mode 2 with BAT bit 3, a 1x1
    # tile maps (size nibbles 3) and no scroll.
    rom_write 0x0600 0x0020
    rom_write 0x0604 0x0010
    rom_write 0x0600 0x0021
    rom_write 0x0604 0x0020
    rom_write 0x0600 0x0022
    rom_write 0x0604 0x0010
    rom_write 0x0600 0x0023
    rom_write 0x0604 0x0020
    rom_write 0x0600 0x0012
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0015
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0016
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0010
    rom_write 0x0604 0x000a
    rom_write 0x0600 0x002c
    rom_write 0x0604 0x3333
    rom_write 0x0600 0x0030
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0031
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0013
    rom_write 0x0604 0x0000
    # Microprogram: two canonical CG fetches, then the BAT fetch, then NOPs.
    rom_write 0x0600 0x0014
    rom_write 0x0604 0x0008
    rom_write 0x0604 0x0009
    rom_write 0x0604 0x0010
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    # Palette entry 0 = 0x0088 (the all-zero backdrop) and entry 17 = 0x8088
    # (the all-0x80 tile), palette offset register 0x05 clear, and both VCE
    # priority registers clear (BG0's nibble is not 0xF).
    rom_write 0x0300 0x0001
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0002
    rom_write 0x0304 0x0088
    rom_write 0x0300 0x0001
    rom_write 0x0304 0x0011
    rom_write 0x0300 0x0002
    rom_write 0x0304 "$1"
    rom_write 0x0300 0x0005
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0008
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0009
    rom_write 0x0304 0x0000
}

bg0_sequence() { bg0_sequence_palette 0x8088; }

# The authored mode-5 fixture sets every gate the reference's non-BAT fast path
# requires: KING memory holds a linear 8x8 direct-colour bitmap at 0x8000 whose
# every Y-pair and U/V halfword is 0x8080, and the bases, priority, program
# control, scroll mode, background mode, size, scroll offsets and microprogram
# are written before the first raster wrap. The microprogram fetches eight CG
# entries in the canonical order and no BAT, so mode 5 without BAT bit 3 takes
# the 16M linear branch. With palette entry 0 = 0x0088 (the all-zero backdrop)
# the composed frame is the converted Y 0x80/U 0x80/V 0x80 colour everywhere.
bg0_mode5_sequence() {
    # KING write address 0x8000 (CG base 0x20 kilobytes) with a +1 halfword
    # step (bits 18 to 27).
    rom_write 0x0600 0x000d
    rom_write 0x0604 0x8000
    rom_write 0x0606 0x0004
    # The linear bitmap: sixty-four halfwords, every Y pair 0x80/0x80 and every
    # shared U/V halfword 0x8080.
    rom_write 0x0600 0x000e
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    rom_write 0x0604 0x8080
    # BG0 BAT base 0, CG base 0x20, matching sub bases, draw priority 1,
    # microprogram control on, endless scroll, mode 5 with BAT bit 3 clear, a
    # 1x1 tile map (size nibbles 3) and no scroll.
    rom_write 0x0600 0x0020
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0021
    rom_write 0x0604 0x0020
    rom_write 0x0600 0x0022
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0023
    rom_write 0x0604 0x0020
    rom_write 0x0600 0x0012
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0015
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0016
    rom_write 0x0604 0x0001
    rom_write 0x0600 0x0010
    rom_write 0x0604 0x0005
    rom_write 0x0600 0x002c
    rom_write 0x0604 0x3333
    rom_write 0x0600 0x0030
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0031
    rom_write 0x0604 0x0000
    rom_write 0x0600 0x0013
    rom_write 0x0604 0x0000
    # Microprogram: eight canonical CG fetches, then NOPs.
    rom_write 0x0600 0x0014
    rom_write 0x0604 0x0000
    rom_write 0x0604 0x0001
    rom_write 0x0604 0x0002
    rom_write 0x0604 0x0003
    rom_write 0x0604 0x0004
    rom_write 0x0604 0x0005
    rom_write 0x0604 0x0006
    rom_write 0x0604 0x0007
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    rom_write 0x0604 0x0100
    # Palette entry 0 = 0x0088 (the all-zero backdrop), palette offset register
    # 0x05 clear, and both VCE priority registers clear.
    rom_write 0x0300 0x0001
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0002
    rom_write 0x0304 0x0088
    rom_write 0x0300 0x0005
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0008
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0009
    rom_write 0x0304 0x0000
}

bg0_sequence
rom_write 0x0300 0x0000
rom_write 0x0304 0x0500
rom_jr_self
new_bg0_image "$bg0_image"

bg0_sequence
rom_write 0x0300 0x0000
rom_write 0x0304 0x0100
rom_jr_self
new_bg0_image "$bg0_off_image"

bg0_mode5_sequence
rom_write 0x0300 0x0000
rom_write 0x0304 0x0500
rom_jr_self
new_bg0_image "$bg0_mode5_image"

# The swapped-order fixture enables BG0 (0x0400) alone while no KING BG0 state
# exists, then runs a countdown that crosses one raster wrap. A same-frame
# reorder is invisible because composition runs only at the line-0 wrap, so the
# swap must cross a wrap: the first VCE-enabled composed frame is the uniform
# entry-0 backdrop, never the tile.
bg0_swapped_sequence() {
    rom_write 0x0300 0x0001
    rom_write 0x0304 0x0000
    rom_write 0x0300 0x0002
    rom_write 0x0304 0x0088
    rom_write 0x0300 0x0000
    rom_write 0x0304 0x0400
    # MOVEA r2, 3
    rom_word 0xa040
    rom_word 0x0003
    # outer: MOVEA r1, 0x8000 (sign-extended to -32768)
    rom_word 0xa020
    rom_word 0x8000
    # inner: ADDI 1, r1, r1
    rom_word 0xa421
    rom_word 0x0001
    # BNE inner (-4)
    rom_word 0x95fc
    # ADDI -1, r2, r2
    rom_word 0xa442
    rom_word 0xffff
    # BNE outer (-14)
    rom_word 0x95f2
    rom_jr_self
}
bg0_swapped_sequence
new_bg0_image "$swapped_image"

# The same eligible mode-2 program with palette entry 17 = 0xFF88 instead of
# 0x8088: Y 0xFF with neutral U and V converts to white, so the composed frame
# must differ from the correct all-0x80 one. It is the wrong-palette control.
bg0_sequence_palette 0xFF88
rom_write 0x0300 0x0000
rom_write 0x0304 0x0500
rom_jr_self
new_bg0_image "$bg0_wrong_palette_image"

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
vce_sha=$(digest "$vce_image")
toggle_sha=$(digest "$toggle_image")
bg0_sha=$(digest "$bg0_image")
bg0_off_sha=$(digest "$bg0_off_image")
bg0_mode5_sha=$(digest "$bg0_mode5_image")
bg0_wrong_palette_sha=$(digest "$bg0_wrong_palette_image")
swapped_sha=$(digest "$swapped_image")
vce_disabled_sha=$(digest "$vce_disabled_image")
stop_sha=$(digest "$stop_image")

build() {
    binary=$1
    digest_value=$2
    compiler=$3
    shift 3
    # The object flavour follows the flags the caller asks for, never the
    # compiler's name: CC=clang must still link the optimized objects.
    objects=$o2_objects
    for build_flag do
        case $build_flag in
            -fsanitize=*) objects=$san_objects ;;
        esac
    done
    $compiler -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
        "$objects/pcfx_machine.o" "$objects/pcfx_adpcm.o" "$objects/pcfx_video.o" \
        "$objects/pcfx_disc.o" "$objects/ovadrive_sha256.o" \
        tools/video-capture.c -DOVADRIVE_TEST_FIRMWARE_SHA256="\"$digest_value\"" \
        "$@" -o "$binary"
}

loop_tool="$scratch/video-capture-loop"
vce_tool="$scratch/video-capture-vce"
toggle_tool="$scratch/video-capture-toggle"
bg0_tool="$scratch/video-capture-bg0"
bg0_off_tool="$scratch/video-capture-bg0-off"
bg0_mode5_tool="$scratch/video-capture-bg0-mode5"
bg0_wrong_palette_tool="$scratch/video-capture-bg0-wrong-palette"
swapped_tool="$scratch/video-capture-bg0-swapped"
vce_disabled_tool="$scratch/video-capture-vce-disabled"
stop_tool="$scratch/video-capture-stop"
nofollow_tool="$scratch/video-capture-no-nofollow"
escape_tool="$scratch/video-capture-descriptor-escape"
fail_tool="$scratch/video-capture-descriptor-fail"
sanitized_loop="$scratch/video-capture-loop-sanitized"
sanitized_vce="$scratch/video-capture-vce-sanitized"
sanitized_bg0="$scratch/video-capture-bg0-sanitized"
sanitized_bg0_off="$scratch/video-capture-bg0-off-sanitized"
sanitized_bg0_mode5="$scratch/video-capture-bg0-mode5-sanitized"
sanitized_bg0_wrong_palette="$scratch/video-capture-bg0-wrong-palette-sanitized"
sanitized_swapped="$scratch/video-capture-bg0-swapped-sanitized"
sanitized_vce_disabled="$scratch/video-capture-vce-disabled-sanitized"
sanitized_stop="$scratch/video-capture-stop-sanitized"

build "$loop_tool" "$loop_sha" "$cc"
build "$vce_tool" "$vce_sha" "$cc"
build "$toggle_tool" "$toggle_sha" "$cc"
build "$bg0_tool" "$bg0_sha" "$cc"
build "$bg0_off_tool" "$bg0_off_sha" "$cc"
build "$bg0_mode5_tool" "$bg0_mode5_sha" "$cc"
build "$bg0_wrong_palette_tool" "$bg0_wrong_palette_sha" "$cc"
build "$swapped_tool" "$swapped_sha" "$cc"
build "$vce_disabled_tool" "$vce_disabled_sha" "$cc"
build "$stop_tool" "$stop_sha" "$cc"
build "$nofollow_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_NO_NOFOLLOW
build "$escape_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_DESCRIPTOR_ESCAPE
build "$fail_tool" "$loop_sha" "$cc" -DOVADRIVE_TEST_DESCRIPTOR_PATH_FAIL
build "$sanitized_loop" "$loop_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_vce" "$vce_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_bg0" "$bg0_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_bg0_off" "$bg0_off_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_bg0_mode5" "$bg0_mode5_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_bg0_wrong_palette" "$bg0_wrong_palette_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_swapped" "$swapped_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_vce_disabled" "$vce_disabled_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_stop" "$stop_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

mkdir "$root" "$root/.local"

# Independently built all-black expected files: a P6 header and 512x480x3
# zero bytes; 512x480x4 zero bytes.
{
    printf 'P6\n512 480\n255\n'
    dd if=/dev/zero bs=737280 count=1 2>/dev/null
} >"$expected_ppm"
dd if=/dev/zero of="$expected_raw" bs=983040 count=1 2>/dev/null

# Independently built non-black expected file for the VCE fixture: the P6
# header then 512x480x3 bytes of 0x80 (palette entry 0x8088 converts to
# 0x00808080). The byte pattern is authored here, never produced by the tool.
# LC_ALL=C keeps tr byte-oriented: in a UTF-8 locale it would emit the
# two-byte multibyte form of U+0080.
{
    printf 'P6\n512 480\n255\n'
    dd if=/dev/zero bs=737280 count=1 2>/dev/null | LC_ALL=C tr '\000' '\200'
} >"$expected_vce_ppm"

# Independently built white expected file for the wrong-palette control: the P6
# header then 512x480x3 bytes of 0xFF (palette entry 17 with value 0xFF88 converts to
# 0x00FFFFFF). The byte pattern is authored here, never produced by the tool.
{
    printf 'P6\n512 480\n255\n'
    dd if=/dev/zero bs=737280 count=1 2>/dev/null | LC_ALL=C tr '\000' '\377'
} >"$expected_palette_ppm"

# check_in DIRECTORY WANT_STATUS WANT_OUTPUT COMMAND...: exact status, empty
# stderr and exact stdout, with the command run from DIRECTORY.
check_in() {
    cases=$((cases + 1))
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

# check_two_cold_boots TOOL IMAGE OUTPUT1 OUTPUT2 EXPECTED_RECORD: two fresh
# capture processes from $root must produce the same complete two-line record
# and byte-identical frames. Each boot has its own stdout file under $scratch
# and its own output path under .local/, so no process state, cached file or
# precomputed frame is shared. The record carries counter and attempts, so
# byte-equal records prove the same guest attempt; the PPM comparison proves
# every frame byte equal.
check_two_cold_boots() {
    cases=$((cases + 1))
    boot_tool=$1
    boot_image=$2
    boot_output1=$3
    boot_output2=$4
    boot_record=$5
    for boot in "$boot_output1:1" "$boot_output2:2"; do
        boot_path=${boot%:*}
        boot_name=${boot##*:}
        boot_status=0
        (cd "$root" && "$boot_tool" --run "$boot_image" 200000 5000 ".local/$boot_path") \
            >"$scratch/two-boot-$boot_name.stdout" \
            2>"$scratch/two-boot-$boot_name.stderr" || boot_status=$?
        if [ "$boot_status" -ne 0 ] ||
            [ -s "$scratch/two-boot-$boot_name.stderr" ] ||
            ! printf '%s\n' "$boot_record" |
                cmp -s - "$scratch/two-boot-$boot_name.stdout"; then
            printf 'Cold boot %s expected status 0 and the pinned record, got status %s\n' \
                "$boot_name" "$boot_status" >&2
            cat "$scratch/two-boot-$boot_name.stdout" \
                "$scratch/two-boot-$boot_name.stderr" >&2
            exit 1
        fi
    done
    cmp -s "$scratch/two-boot-1.stdout" "$scratch/two-boot-2.stdout" || {
        printf '%s\n' 'The two cold-boot records differ.' >&2
        exit 1
    }
    cmp -s "$root/.local/$boot_output1" "$root/.local/$boot_output2" || {
        printf '%s\n' 'The two cold-boot frames differ.' >&2
        exit 1
    }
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
check 5 'outcome=host-error reason=usage' "$loop_tool" --run-vce "$loop_image" 4 5000
check 5 'outcome=host-error reason=usage' "$loop_tool" --run-vce "$loop_image" 200000001 5000 .local/x.ppm
check 5 'outcome=host-error reason=usage' "$bg0_tool" \
    --run-vce-masked "$bg0_image" 4 5000
[ ! -e "$root/.local/bg0-masked.ppm" ] || {
    printf '%s\n' 'The masked-mode usage refusal created its output file.' >&2
    exit 1
}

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

# The authored VCE fixture writes a layer bit and a palette entry before the
# first wrap, so the first completed frame is the converted entry-0 backdrop.
# Both the unchanged --run and the waiting --run-vce capture that same frame,
# byte-identical to the independently built all-0x80 PPM.
captured_vce='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=245760
outcome=captured format=ppm bytes=737295 attempts=119674'
check_in "$root" 0 "$captured_vce" "$vce_tool" \
    --run "$vce_image" 200000 5000 .local/vce-run.ppm
[ "$(wc -c <"$root/.local/vce-run.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/vce-run.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The VCE --run PPM did not match the expected file.' >&2
    exit 1
}
check_in "$root" 0 "$captured_vce" "$vce_tool" \
    --run-vce "$vce_image" 200000 5000 .local/vce-wait.ppm
[ "$(wc -c <"$root/.local/vce-wait.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/vce-wait.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The VCE --run-vce PPM did not match the expected file.' >&2
    exit 1
}

# The authored VCE entry-0 frame must also be reproducible across two separate
# cold-boot processes: identical complete records at the same guest attempt and
# identical 737295-byte PPMs, each matching the independently authored all-0x80
# file.
check_two_cold_boots "$vce_tool" "$vce_image" \
    cold-vce-a.ppm cold-vce-b.ppm "$captured_vce"
for cold_vce in "$root/.local/cold-vce-a.ppm" "$root/.local/cold-vce-b.ppm"; do
    [ "$(wc -c <"$cold_vce" | tr -d ' ')" -eq 737295 ] &&
        cmp -s "$cold_vce" "$expected_vce_ppm" || {
        printf '%s\n' 'A VCE cold-boot PPM did not match the expected file.' >&2
        exit 1
    }
done

# The video-disabled control writes palette entry 0 = 0x8088 but never sets a
# layer bit, so the frame is composed without any layer and is all-zero: a
# non-zero palette cannot explain the black. --run captures it directly; no
# layer bit ever latches, so --run-vce would wait out its budget instead.
captured_vce_disabled='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=ppm bytes=737295 attempts=119674'
check_in "$root" 0 "$captured_vce_disabled" "$vce_disabled_tool" \
    --run "$vce_disabled_image" 200000 5000 .local/vce-disabled.ppm
[ "$(wc -c <"$root/.local/vce-disabled.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/vce-disabled.ppm" "$expected_ppm" || {
    printf '%s\n' 'The video-disabled PPM was not the all-zero frame.' >&2
    exit 1
}

# The authored BG0 fixture sets every fast-path gate before the first wrap, so
# the unchanged --run captures the tile drawn over the entry-0 backdrop: every
# pixel is entry 17, byte-identical to the independently built all-0x80 PPM.
# The enable-cleared control leaves only the VDC background set, so BG0 declines
# and every pixel is entry 0, byte-identical to the all-zero PPM.
captured_bg0='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=245760
outcome=captured format=ppm bytes=737295 attempts=119776'
check_in "$root" 0 "$captured_bg0" "$bg0_tool" \
    --run "$bg0_image" 200000 5000 .local/bg0.ppm
[ "$(wc -c <"$root/.local/bg0.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The BG0 PPM did not match the expected file.' >&2
    exit 1
}

# The same canonical eligible image through the waiting --run-vce mode latches on
# the BG0 layer bit and captures the tile: the unchanged machine's positive case,
# byte-identical to the independently built all-0x80 PPM and required to differ
# from the all-zero backdrop. It is the case whose two mutations must fail.
captured_bg0_vce='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=245760
outcome=captured format=ppm bytes=737295 attempts=119776'
check_in "$root" 0 "$captured_bg0_vce" "$bg0_tool" \
    --run-vce "$bg0_image" 200000 5000 .local/bg0-vce.ppm
[ "$(wc -c <"$root/.local/bg0-vce.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0-vce.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The canonical BG0 --run-vce PPM did not match the tile.' >&2
    exit 1
}
! cmp -s "$root/.local/bg0-vce.ppm" "$expected_ppm" || {
    printf '%s\n' 'The canonical BG0 --run-vce PPM did not differ from the backdrop.' >&2
    exit 1
}
captured_bg0_off='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=ppm bytes=737295 attempts=119776'
check_in "$root" 0 "$captured_bg0_off" "$bg0_off_tool" \
    --run "$bg0_off_image" 200000 5000 .local/bg0-off.ppm
[ "$(wc -c <"$root/.local/bg0-off.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0-off.ppm" "$expected_ppm" || {
    printf '%s\n' 'The BG0-cleared PPM did not match the expected file.' >&2
    exit 1
}

# The BG0 mask is host-only and changes no guest state, so the same canonical
# eligible image under --run-vce-masked composes the uniform entry-0 backdrop:
# all-zero, byte-identical to the independently built all-zero PPM and required
# to differ from the tile. A masked capture that still showed the tile fails.
captured_bg0_masked='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=ppm bytes=737295 attempts=119776'
check_in "$root" 0 "$captured_bg0_masked" "$bg0_tool" \
    --run-vce-masked "$bg0_image" 200000 5000 .local/bg0-masked.ppm
[ "$(wc -c <"$root/.local/bg0-masked.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0-masked.ppm" "$expected_ppm" || {
    printf '%s\n' 'The BG0-masked PPM was not the all-zero backdrop.' >&2
    exit 1
}
! cmp -s "$root/.local/bg0-masked.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The BG0-masked PPM did not differ from the tile.' >&2
    exit 1
}

# The swapped-order control enables BG0 before any KING BG0 state exists and
# crosses one wrap, so the unchanged --run-vce captures the uniform backdrop:
# nonblack=0, byte-identical to the independently built all-zero PPM and
# required to differ from the tile. A regression back to the tile, or a
# same-frame swap that never crosses a wrap, fails here. Scope: it proves
# latch/timing only; with KING memory reset-zero an eligibility-gate bypass
# would still compose this same backdrop, so that bypass is covered by the
# witness gate controls instead.
captured_swapped='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=0
outcome=captured format=ppm bytes=737295 attempts=179508'
check_in "$root" 0 "$captured_swapped" "$swapped_tool" \
    --run-vce "$swapped_image" 200000 5000 .local/swapped.ppm
[ "$(wc -c <"$root/.local/swapped.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/swapped.ppm" "$expected_ppm" || {
    printf '%s\n' 'The swapped-order PPM was not the all-zero backdrop.' >&2
    exit 1
}
! cmp -s "$root/.local/swapped.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The swapped-order PPM did not differ from the tile.' >&2
    exit 1
}

# The authored mode-5 fixture writes an eligible non-BAT 16M BG0 state before
# the first wrap, so the unchanged --run captures the linear bitmap over the
# entry-0 backdrop: every pixel is the direct-colour Y 0x80/U 0x80/V 0x80,
# byte-identical to the independently built all-0x80 PPM.
captured_bg0_mode5='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=245760
outcome=captured format=ppm bytes=737295 attempts=119828'
check_in "$root" 0 "$captured_bg0_mode5" "$bg0_mode5_tool" \
    --run "$bg0_mode5_image" 200000 5000 .local/bg0-mode5.ppm
[ "$(wc -c <"$root/.local/bg0-mode5.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0-mode5.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The mode-5 BG0 PPM did not match the expected file.' >&2
    exit 1
}

# The same authored mode-5 frame from two separate cold-boot processes must
# agree byte-for-byte: identical complete records at the same guest attempt and
# identical 737295-byte PPMs, each also matching the independently authored
# all-0x80 file.
check_two_cold_boots "$bg0_mode5_tool" "$bg0_mode5_image" \
    cold-mode5-a.ppm cold-mode5-b.ppm "$captured_bg0_mode5"
for cold_mode5 in "$root/.local/cold-mode5-a.ppm" "$root/.local/cold-mode5-b.ppm"; do
    [ "$(wc -c <"$cold_mode5" | tr -d ' ')" -eq 737295 ] &&
        cmp -s "$cold_mode5" "$expected_vce_ppm" || {
        printf '%s\n' 'A mode-5 cold-boot PPM did not match the expected file.' >&2
        exit 1
    }
done

# The wrong-palette control runs the same eligible mode-2 program with entry 17
# = 0xFF88. The composed frame must match the independently built all-0xFF PPM
# and differ from the correct all-0x80 one: if the two frames were equal the
# composition would not be reading the palette, so the comparison would be
# dead.
captured_bg0_wrong_palette='frame=captured counter=1 width=512 height=480 pixels=245760 nonblack=245760
outcome=captured format=ppm bytes=737295 attempts=119776'
check_in "$root" 0 "$captured_bg0_wrong_palette" "$bg0_wrong_palette_tool" \
    --run "$bg0_wrong_palette_image" 200000 5000 .local/bg0-wrong-palette.ppm
[ "$(wc -c <"$root/.local/bg0-wrong-palette.ppm" | tr -d ' ')" -eq 737295 ] &&
    cmp -s "$root/.local/bg0-wrong-palette.ppm" "$expected_palette_ppm" ||
    {
    printf '%s\n' 'The wrong-palette PPM did not match the white expected file.' >&2
    exit 1
}
! cmp -s "$root/.local/bg0-wrong-palette.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The wrong-palette PPM did not differ from the correct one.' >&2
    exit 1
}

# Liveness of the agreement comparator: copy the correct frame, flip one byte,
# and require cmp to distinguish the copy from its source. This proves the
# comparator used by the cold-boot checks is not a constant "equal", without
# relying on the two authored oracles differing for an unrelated reason.
cp "$root/.local/bg0.ppm" "$root/.local/bg0-corrupt.ppm" &&
    printf '\377' | dd of="$root/.local/bg0-corrupt.ppm" bs=1 seek=100 conv=notrunc 2>/dev/null &&
    ! cmp -s "$root/.local/bg0.ppm" "$root/.local/bg0-corrupt.ppm" || {
    printf '%s\n' 'The liveness control could not distinguish a corrupted copy from its source.' >&2
    exit 1
}
rm -f "$root/.local/bg0-corrupt.ppm"
cases=$((cases + 1))

# The toggle fixture clears the layer bits before the first wrap. The frame
# that completes after the latch is therefore composed without a layer and must
# not be written as a misleading black capture: the wait continues to the
# attempt budget and leaves no file. The runtime ceiling is the accepted
# maximum so the attempt budget deterministically expires first on any host.
check_in "$root" 4 'outcome=budget-exhausted limit=attempts attempts=200000' \
    "$toggle_tool" --run-vce "$toggle_image" 200000 120000 .local/vce-toggle.ppm
[ ! -e "$root/.local/vce-toggle.ppm" ] || {
    printf '%s\n' 'The toggled-off --run-vce capture created its output file.' >&2
    exit 1
}

# Without any VCE layer write the wait flag never latches, so a full attempt
# budget ends the run with no file (the anchor frame stays black). The accepted
# maximum runtime keeps the attempt budget the deterministic limit on any host.
check_in "$root" 4 'outcome=budget-exhausted limit=attempts attempts=200000' \
    "$loop_tool" --run-vce "$loop_image" 200000 120000 .local/vce-none.ppm
[ ! -e "$root/.local/vce-none.ppm" ] || {
    printf '%s\n' 'The no-enable --run-vce capture created its output file.' >&2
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
cases=$((cases + 1))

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
check_in "$root" 0 "$captured_vce" asan "$sanitized_vce" \
    --run-vce "$vce_image" 200000 5000 .local/vce-wait.ppm
cmp -s "$root/.local/vce-wait.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The sanitized VCE capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0" asan "$sanitized_bg0" \
    --run "$bg0_image" 200000 5000 .local/bg0.ppm
cmp -s "$root/.local/bg0.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The sanitized BG0 capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0_vce" asan "$sanitized_bg0" \
    --run-vce "$bg0_image" 200000 5000 .local/bg0-vce-sanitized.ppm
cmp -s "$root/.local/bg0-vce-sanitized.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The sanitized canonical BG0 --run-vce capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0_masked" asan "$sanitized_bg0" \
    --run-vce-masked "$bg0_image" 200000 5000 .local/bg0-masked-sanitized.ppm
cmp -s "$root/.local/bg0-masked-sanitized.ppm" "$expected_ppm" || {
    printf '%s\n' 'The sanitized BG0-masked capture was not the backdrop.' >&2
    exit 1
}
check_in "$root" 0 "$captured_swapped" asan "$sanitized_swapped" \
    --run-vce "$swapped_image" 200000 5000 .local/swapped-sanitized.ppm
cmp -s "$root/.local/swapped-sanitized.ppm" "$expected_ppm" || {
    printf '%s\n' 'The sanitized swapped-order capture was not the backdrop.' >&2
    exit 1
}
! cmp -s "$root/.local/swapped-sanitized.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The sanitized swapped-order capture did not differ from the tile.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0_off" asan "$sanitized_bg0_off" \
    --run "$bg0_off_image" 200000 5000 .local/bg0-off.ppm
cmp -s "$root/.local/bg0-off.ppm" "$expected_ppm" || {
    printf '%s\n' 'The sanitized BG0-cleared capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0_mode5" asan "$sanitized_bg0_mode5" \
    --run "$bg0_mode5_image" 200000 5000 .local/bg0-mode5.ppm
cmp -s "$root/.local/bg0-mode5.ppm" "$expected_vce_ppm" || {
    printf '%s\n' 'The sanitized mode-5 BG0 capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_bg0_wrong_palette" \
    asan "$sanitized_bg0_wrong_palette" \
    --run "$bg0_wrong_palette_image" 200000 5000 .local/bg0-wrong-palette.ppm
cmp -s "$root/.local/bg0-wrong-palette.ppm" "$expected_palette_ppm" || {
    printf '%s\n' 'The sanitized wrong-palette capture did not match.' >&2
    exit 1
}
check_in "$root" 0 "$captured_vce_disabled" asan "$sanitized_vce_disabled" \
    --run "$vce_disabled_image" 200000 5000 .local/vce-disabled.ppm
cmp -s "$root/.local/vce-disabled.ppm" "$expected_ppm" || {
    printf '%s\n' 'The sanitized video-disabled capture did not match.' >&2
    exit 1
}
check_in "$root" 4 'outcome=budget-exhausted limit=attempts attempts=1000' \
    asan "$sanitized_loop" --run "$loop_image" 1000 5000 .local/budget.ppm
check_in "$root" 3 \
    'outcome=guest-stop fault=unsupported-opcode pc=0xffffff00 address=0xffffff00 opcode=0x1b attempts=2' \
    asan "$sanitized_stop" --run "$stop_image" 10 5000 .local/stop.ppm

printf 'pass video-capture cases=%s\n' "$cases"
printf '%s\n' '# authored video capture admission, bounds, containment and output passed'
