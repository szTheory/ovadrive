#!/bin/sh
# Authored video-probe fixtures and exact-output harness. Builds the probe
# with each fixture's independently computed digest (the machine is
# unchanged), then proves admission, the bounded run, every attributed layer
# and the negative controls. Every positive case compares the complete stdout,
# so record-format drift fails the gate.
# Usage: tests/video_probe.sh <cc> <clang> <scratch>
set -eu

cc=$1
clang=$2
scratch=$3
# One count per case the harness runs, including the direct block below that
# bypasses the shared check helper, so the gate's pass set changes if a case
# is dropped.
cases=0
# The three core sources are compiled once per flavour and reused by every
# fixture build below; only the tool source carries the per-fixture digest.
o2_objects="$scratch/objects-o2"
san_objects="$scratch/objects-san"
mkdir -p "$o2_objects" "$san_objects"
for source in pcfx_machine pcfx_adpcm pcfx_video pcfx_disc ovadrive_media ovadrive_sha256; do
    $cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
        -c "src/$source.c" -o "$o2_objects/$source.o"
    $clang -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
        -fsanitize=address,undefined -fno-sanitize-recover=all \
        -fno-omit-frame-pointer -Isrc -c "src/$source.c" \
        -o "$san_objects/$source.o"
done
positive="$scratch/vdc-a image"
negative="$scratch/uniform image"
vdcb="$scratch/vdc-b image"
bg0="$scratch/bg0 image"
bg3="$scratch/bg3 image"
bg0_uniform="$scratch/bg0 uniform image"
rainbow="$scratch/rainbow image"
looping="$scratch/looping image"
king_stop="$scratch/king stop image"
stop="$scratch/guest stop image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"

# Authored instruction stream. Reset is JR -0xf0 to 0xffffff00 and the handler
# loops at its end, so every event's attempt and PC are fixed by the program.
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

# VDC-A: register 5 display bits 0x00c0, then two distinct non-zero halfwords.
rom_write 0x0400 0x0005
rom_write 0x0404 0x00c0
rom_write 0x0400 0x0002
rom_write 0x0404 0x1111
rom_write 0x0404 0x2222
rom_jr_self
new_image "$positive"

# The same path without a control write: register 2 holds two identical
# non-zero halfwords and no layer is enabled.
rom_write 0x0400 0x0002
rom_write 0x0404 0x1111
rom_write 0x0404 0x1111
rom_jr_self
new_image "$negative"

# VDC-B control bits latch the vdc-b layer instead.
rom_write 0x0500 0x0005
rom_write 0x0504 0x00c0
rom_write 0x0500 0x0002
rom_write 0x0504 0x1111
rom_write 0x0504 0x2222
rom_jr_self
new_image "$vdcb"

# KING window helper: retain BAT and CG bases for one BG and write two
# distinct halfwords at the base (base units of 1024 halfwords, 2 KiB).
king_bg() {
    bat=$1
    cg=$2
    base=$3
    second=$4
    rom_write 0x0600 0x000d
    rom_write 0x0604 $(($3 * 1024))
    rom_write 0x0606 0x0004
    rom_write 0x0600 0x000e
    rom_write 0x0604 0x1111
    rom_write 0x0604 "$second"
    rom_write 0x0600 "$bat"
    rom_write 0x0604 "$base"
    rom_write 0x0600 "$cg"
    rom_write 0x0604 "$base"
}

# BG0: VCE picture mode bit 10 enables it, with a distinct KING window.
king_bg 0x0020 0x0021 0 0x2222
rom_write 0x0300 0x0000
rom_write 0x0304 0x0400
rom_jr_self
new_image "$bg0"

# BG3: VCE bit 13, bases at KING register 0x2a/0x2b in a later window.
king_bg 0x002a 0x002b 1 0x2222
rom_write 0x0300 0x0000
rom_write 0x0304 0x2000
rom_jr_self
new_image "$bg3"

# Enabled but empty: BG0's bit is set and the window holds identical
# halfwords, so no frame line may appear.
king_bg 0x0020 0x0021 0 0x1111
rom_write 0x0300 0x0000
rom_write 0x0304 0x0400
rom_jr_self
new_image "$bg0_uniform"

# RAINBOW: two distinct KING halfwords, the KING 0x40 transfer enable and
# VCE picture mode bit 14.
king_bg 0x0020 0x0021 0 0x2222
rom_write 0x0600 0x0040
rom_write 0x0604 0x0001
rom_write 0x0300 0x0000
rom_write 0x0304 0x4000
rom_jr_self
new_image "$rainbow"

# A tight loop that never enables a layer, for the runtime limit.
rom_jr_self
new_image "$looping"

# KING memory activity followed by the reserved opcode, which stops.
rom_write 0x0600 0x000d
rom_write 0x0604 0x0000
rom_write 0x0606 0x0004
rom_write 0x0600 0x000e
rom_write 0x0604 0x1111
rom_word 0x6c00
new_image "$king_stop"

# The reserved opcode alone.
rom_word 0x6c00
new_image "$stop"

cp "$positive" "$wrong"
printf '\001' | dd of="$wrong" bs=1 conv=notrunc 2>/dev/null
printf '\000' >"$short"
cp "$positive" "$oversized"
printf '\000' >>"$oversized"
mkfifo "$pipe"

digest() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

positive_sha=$(digest "$positive")
negative_sha=$(digest "$negative")
vdcb_sha=$(digest "$vdcb")
bg0_sha=$(digest "$bg0")
bg3_sha=$(digest "$bg3")
bg0_uniform_sha=$(digest "$bg0_uniform")
rainbow_sha=$(digest "$rainbow")
looping_sha=$(digest "$looping")
king_stop_sha=$(digest "$king_stop")
stop_sha=$(digest "$stop")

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
        "$objects/pcfx_disc.o" "$objects/ovadrive_media.o" \
        "$objects/ovadrive_sha256.o" \
        tools/video-probe.c -DOVADRIVE_TEST_FIRMWARE_SHA256="\"$digest_value\"" \
        "$@" -o "$binary"
}

production="$scratch/video-probe-production"
authored="$scratch/video-probe-authored"
negative_probe="$scratch/video-probe-negative"
vdcb_probe="$scratch/video-probe-vdcb"
bg0_probe="$scratch/video-probe-bg0"
bg3_probe="$scratch/video-probe-bg3"
bg0_uniform_probe="$scratch/video-probe-bg0-uniform"
rainbow_probe="$scratch/video-probe-rainbow"
looping_probe="$scratch/video-probe-looping"
king_stop_probe="$scratch/video-probe-king-stop"
stop_probe="$scratch/video-probe-stop"

build "$production" "unused" "$cc"
build "$authored" "$positive_sha" "$cc"
build "$negative_probe" "$negative_sha" "$cc"
build "$vdcb_probe" "$vdcb_sha" "$cc"
build "$bg0_probe" "$bg0_sha" "$cc"
build "$bg3_probe" "$bg3_sha" "$cc"
build "$bg0_uniform_probe" "$bg0_uniform_sha" "$cc"
build "$rainbow_probe" "$rainbow_sha" "$cc"
build "$looping_probe" "$looping_sha" "$cc"
build "$king_stop_probe" "$king_stop_sha" "$cc"
build "$stop_probe" "$stop_sha" "$cc"

sanitized="$scratch/video-probe-sanitized"
sanitized_negative="$scratch/video-probe-sanitized-negative"
sanitized_bg0="$scratch/video-probe-sanitized-bg0"
sanitized_rainbow="$scratch/video-probe-sanitized-rainbow"
build "$sanitized" "$positive_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_negative" "$negative_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_bg0" "$bg0_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$sanitized_rainbow" "$rainbow_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

# The frame-sampled layer modes: the public authored OVABOOT1 container, the
# authored firmware with and without its cue, the BG0-masked backdrop oracle,
# the planted stable-predicate mutation and the sanitizer variants.
mkdir -p "$scratch/media"
$cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc -Itests \
    tools/make-ovaboot1.c -o "$scratch/make-ovaboot1"
"$scratch/make-ovaboot1" "$scratch/media"
ovb="$scratch/media/ovaboot1.ovb"
cue="$scratch/media/ovaboot1.cue"

layer_ovb="$scratch/video-probe-layer-ovb"
layer_ovb_sanitized="$scratch/video-probe-layer-ovb-sanitized"
layer_ovb_mutated="$scratch/video-probe-layer-ovb-mutated"
layer_run="$scratch/video-probe-layer-run"
layer_run_sanitized="$scratch/video-probe-layer-run-sanitized"

build "$layer_ovb" "unused" "$cc"
build "$layer_ovb_sanitized" "unused" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
build "$layer_ovb_mutated" "unused" "$cc" -DOVADRIVE_TEST_MUTATE_FRAME
build "$layer_run" "$positive_sha" "$cc"
build "$layer_run_sanitized" "$positive_sha" "$clang" \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

check() {
    cases=$((cases + 1))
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
frame=non-uniform-vram attempt=119673 pc=0xffffff28 layer=vdc-a
counts=vdc-a=2/1 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=1 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=vdc-a'
check 0 "$reached" "$authored" --run "$positive" 200000 5000
check 0 "$reached" "$authored" --run "$positive" 200000 5000

vdcb_reached='event=video-enable attempt=5 pc=0xffffff0c layer=vdc-b
frame=non-uniform-vram attempt=119673 pc=0xffffff28 layer=vdc-b
counts=vdc-a=0/0 vdc-b=2/1 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=1 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=vdc-b'
check 0 "$vdcb_reached" "$vdcb_probe" --run "$vdcb" 200000 5000

bg0_reached='event=video-enable attempt=25 pc=0xffffff5c layer=bg0
frame=non-uniform-vram attempt=119682 pc=0xffffff60 layer=bg0
counts=vdc-a=0/0 vdc-b=0/0 bg0=2/1 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=1 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=bg0'
check 0 "$bg0_reached" "$bg0_probe" --run "$bg0" 200000 5000

bg3_reached='event=video-enable attempt=25 pc=0xffffff5c layer=bg3
frame=non-uniform-vram attempt=119682 pc=0xffffff60 layer=bg3
counts=vdc-a=0/0 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=2/1 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=1 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=bg3'
check 0 "$bg3_reached" "$bg3_probe" --run "$bg3" 200000 5000

rainbow_reached='event=video-enable attempt=29 pc=0xffffff6c layer=rainbow
frame=non-uniform-vram attempt=119685 pc=0xffffff70 layer=rainbow
counts=vdc-a=0/0 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=2/1
layers=vdc-a=0 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=1
vce=vdc-bg=0 vdc-spr=0
outcome=reached layer=rainbow'
check 0 "$rainbow_reached" "$rainbow_probe" --run "$rainbow" 200000 5000

budget='counts=vdc-a=0/0 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=budget-exhausted limit=attempts pc=0xffffff18 attempts=5000'
check 4 "$budget" "$negative_probe" --run "$negative" 5000 5000

# Enabled but empty: the enable line appears, no frame line, and the run ends
# on its attempt budget.
empty='event=video-enable attempt=25 pc=0xffffff5c layer=bg0
counts=vdc-a=0/0 vdc-b=0/0 bg0=2/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=1 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0
outcome=budget-exhausted limit=attempts pc=0xffffff60 attempts=200000'
check 4 "$empty" "$bg0_uniform_probe" --run "$bg0_uniform" 200000 5000

# The runtime limit's attempt count and PC depend on host speed, so only the
# fixed lines and the outcome prefix are compared.
got_status=0
"$looping_probe" --run "$looping" 200000 1 >"$scratch/probe.stdout" \
    2>"$scratch/probe.stderr" || got_status=$?
runtime_head='counts=vdc-a=0/0 vdc-b=0/0 bg0=0/0 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=0/0
layers=vdc-a=0 vdc-b=0 bg0=0 bg1=0 bg2=0 bg3=0 rainbow=0
vce=vdc-bg=0 vdc-spr=0'
printf '%s\n' "$runtime_head" >"$scratch/runtime-head"
if [ "$got_status" -ne 4 ] || [ -s "$scratch/probe.stderr" ] ||
    ! sed -n '1,3p' "$scratch/probe.stdout" | cmp -s - "$scratch/runtime-head" ||
    ! grep -Eq '^outcome=budget-exhausted limit=runtime pc=(0xffffff00|0xfffffff0) attempts=[0-9][0-9]*$' "$scratch/probe.stdout"; then
    printf '%s\n' 'The video probe did not exhaust its runtime limit.' >&2
    cat "$scratch/probe.stdout" "$scratch/probe.stderr" >&2
    exit 1
fi
cases=$((cases + 1))

check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff28 address=0xffffff28 opcode=0x1b attempts=12' \
    "$king_stop_probe" --run "$king_stop" 20 5000
check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff00 address=0xffffff00 opcode=0x1b attempts=2' \
    "$stop_probe" --run "$stop" 10 5000

echo "$positive_sha" >"$scratch/positive.sha256"
echo "$negative_sha" >"$scratch/negative.sha256"
echo "$stop_sha" >"$scratch/stop.sha256"

# The sanitized builds must produce the same records with no report.
check 0 "$reached" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized" --run "$positive" 200000 5000
check 4 "$budget" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized_negative" \
    --run "$negative" 5000 5000
check 0 "$bg0_reached" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized_bg0" --run "$bg0" 200000 5000
check 0 "$rainbow_reached" env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
    UBSAN_OPTIONS=halt_on_error=1 "$sanitized_rainbow" \
    --run "$rainbow" 200000 5000

# ---- Frame-sampled layer modes -----------------------------------------

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}

require_exact_line() {
    grep -qxF "$2" "$1" || fail "The layer record is missing: $2"
}

require_pattern() {
    grep -Eq "$2" "$1" || fail "The layer record is missing a line matching: $2"
}

# The record must carry no path, digest or pixel word (T-18-05). The counts
# line's nonzero/distinct separator is the one slash the schema allows.
record_is_path_free() {
    if sed '/^counts=/d' "$1" | grep -Eq '/|[0-9a-fA-F]{64}|0x'; then
        fail 'The layer record carries a path, a digest or a pixel word.'
    fi
}

# The authored container cold-boots twice in lockstep and stops at the
# frame-300 sample. The two records must agree byte for byte.
layer_ovb_1="$scratch/layer-ovb-1.txt"
layer_ovb_2="$scratch/layer-ovb-2.txt"
"$layer_ovb" --layer-ovb "$ovb" 200000000 120000 >"$layer_ovb_1" ||
    fail 'The first layer-ovb run failed.'
cases=$((cases + 1))
"$layer_ovb" --layer-ovb "$ovb" 200000000 120000 >"$layer_ovb_2" ||
    fail 'The second layer-ovb run failed.'
cases=$((cases + 1))
cmp -s "$layer_ovb_1" "$layer_ovb_2" ||
    fail 'The two layer-ovb records differ.'
{
    printf 'runs=2\nagree=1\n'
    cat "$layer_ovb_1"
} >"$scratch/layer-ovb-record.txt"
require_exact_line "$scratch/layer-ovb-record.txt" 'runs=2'
require_exact_line "$scratch/layer-ovb-record.txt" 'agree=1'

require_exact_line "$layer_ovb_1" 'probe=layer'
require_exact_line "$layer_ovb_1" 'media=authored-ovb'
require_exact_line "$layer_ovb_1" 'visible_layer=king-bg0'
require_pattern "$layer_ovb_1" '^first_visible_frame=[0-9][0-9]*$'
require_pattern "$layer_ovb_1" \
    '^frame=8 nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=1 stable=1$'
require_pattern "$layer_ovb_1" \
    '^frame=60 nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=1 stable=1$'
require_pattern "$layer_ovb_1" \
    '^frame=120 nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=1 stable=1$'
require_pattern "$layer_ovb_1" \
    '^frame=300 nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=1 stable=1$'
require_exact_line "$layer_ovb_1" \
    'bram=blank bram_written=0 bram_outcome=not-applicable'
require_exact_line "$layer_ovb_1" 'outcome=reached'
require_pattern "$layer_ovb_1" '^attempts=[0-9][0-9]*$'
require_pattern "$layer_ovb_1" '^counts='
require_pattern "$layer_ovb_1" '^layers='
require_pattern "$layer_ovb_1" '^vram_first_nonuniform_layer='
record_is_path_free "$layer_ovb_1"
printf 'pass layer probe names the visible BG0 layer and samples four frames\n'

# The sanitized two-machine path must match the optimized record.
env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    "$layer_ovb_sanitized" --layer-ovb "$ovb" 200000000 120000 \
    >"$scratch/layer-ovb-sanitized.txt" ||
    fail 'The sanitized layer-ovb run failed.'
cases=$((cases + 1))
cmp -s "$layer_ovb_1" "$scratch/layer-ovb-sanitized.txt" ||
    fail 'The sanitized layer-ovb record differs from the optimized record.'

# The planted one-bit mutation must make the stable predicate fail at every
# sample; the unmutated build above asserts stable=1.
"$layer_ovb_mutated" --layer-ovb "$ovb" 200000000 120000 \
    >"$scratch/layer-ovb-mutated.txt" ||
    fail 'The mutated layer-ovb run failed.'
cases=$((cases + 1))
for frame in 8 60 120 300; do
    require_pattern "$scratch/layer-ovb-mutated.txt" \
        "^frame=$frame nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=1 stable=0\$"
done

# The authored firmware runs with and without the authored cue through the
# media adapter; each pair of runs must agree byte for byte.
layer_disc_1="$scratch/layer-disc-1.txt"
layer_disc_2="$scratch/layer-disc-2.txt"
layer_nodisc_1="$scratch/layer-nodisc-1.txt"
layer_nodisc_2="$scratch/layer-nodisc-2.txt"
"$layer_run" --layer-run "$positive" 200000000 120000 --disc "$cue" \
    >"$layer_disc_1" || fail 'The first with-disc layer run failed.'
cases=$((cases + 1))
"$layer_run" --layer-run "$positive" 200000000 120000 --disc "$cue" \
    >"$layer_disc_2" || fail 'The second with-disc layer run failed.'
cases=$((cases + 1))
cmp -s "$layer_disc_1" "$layer_disc_2" ||
    fail 'The two with-disc layer records differ.'
{
    printf 'runs=2\nagree=1\n'
    cat "$layer_disc_1"
} >"$scratch/layer-disc-record.txt"
"$layer_run" --layer-run "$positive" 200000000 120000 \
    >"$layer_nodisc_1" || fail 'The first no-disc layer run failed.'
cases=$((cases + 1))
"$layer_run" --layer-run "$positive" 200000000 120000 \
    >"$layer_nodisc_2" || fail 'The second no-disc layer run failed.'
cases=$((cases + 1))
cmp -s "$layer_nodisc_1" "$layer_nodisc_2" ||
    fail 'The two no-disc layer records differ.'
{
    printf 'runs=2\nagree=1\n'
    cat "$layer_nodisc_1"
} >"$scratch/layer-nodisc-record.txt"

for record in "$layer_disc_1" "$layer_nodisc_1"; do
    require_exact_line "$record" 'probe=layer'
    require_exact_line "$record" 'visible_layer=none'
    require_exact_line "$record" 'first_visible_frame=none'
    require_exact_line "$record" 'outcome=reached'
    require_exact_line "$record" \
        'bram=blank bram_written=0 bram_outcome=accepted'
    require_pattern "$record" '^counts='
    require_pattern "$record" '^layers='
    require_pattern "$record" '^attempts=[0-9][0-9]*$'
    record_is_path_free "$record"
done
require_exact_line "$layer_disc_1" 'media=present'
require_exact_line "$layer_nodisc_1" 'media=absent'
for record in "$layer_disc_1" "$layer_nodisc_1"; do
    for frame in 8 60 120 300; do
        require_pattern "$record" \
            "^frame=$frame nonblack=0 distinct_capped=1 differs_from_masked=0 stable=1\$"
    done
done

# The sanitized with-disc path must match the optimized record.
env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
    "$layer_run_sanitized" --layer-run "$positive" 200000000 120000 \
    --disc "$cue" >"$scratch/layer-run-sanitized.txt" ||
    fail 'The sanitized layer run failed.'
cases=$((cases + 1))
cmp -s "$layer_disc_1" "$scratch/layer-run-sanitized.txt" ||
    fail 'The sanitized layer record differs from the optimized record.'
printf 'pass layer probe runs with and without the authored disc and two runs agree\n'

# Typed, path-free refusals; each writes no record.
printf 'not-a-container-16' >"$scratch/bad.ovb"
printf 'garbage\n' >"$scratch/bad.cue"
mkfifo "$scratch/non-regular.cue"
check 1 'outcome=rejected-admission reason=missing' "$layer_ovb" \
    --layer-ovb "$scratch/missing.ovb" 200000000 120000
check 1 'outcome=rejected-admission reason=disc-malformed' "$layer_ovb" \
    --layer-ovb "$scratch/bad.ovb" 200000000 120000
check 1 'outcome=rejected-admission reason=missing' "$layer_run" \
    --layer-run "$scratch/missing image" 200000000 120000
check 1 'outcome=rejected-admission reason=wrong-identity' "$production" \
    --layer-run "$positive" 200000000 120000
check 1 'outcome=rejected-admission reason=missing' "$layer_run" \
    --layer-run "$positive" 200000000 120000 --disc "$scratch/missing.cue"
check 1 'outcome=rejected-admission reason=disc-unknown-directive' "$layer_run" \
    --layer-run "$positive" 200000000 120000 --disc "$scratch/bad.cue"
check 5 'outcome=host-error reason=usage' "$layer_run" \
    --layer-run "$positive" 0 5000
check 5 'outcome=host-error reason=usage' "$layer_run" \
    --layer-run "$positive" 200000001 5000
check 1 'outcome=rejected-admission reason=not-regular' "$layer_run" \
    --layer-run "$positive" 200000000 120000 --disc "$scratch/non-regular.cue"
printf 'pass layer probe refuses a missing or malformed input\n'

# ---- Authored capability pre-flight -----------------------------------
# The Phase 23 pre-flight composes each authored layer fixture on two cold
# runs and records which layer the guest enables and whether the composed
# frame differs from the entry-0 backdrop. The OVABOOT1 container is the
# authored first screen and its composition decides the renderer; the raw
# fixtures are enablement controls and never override that decision. No
# retail media, no firmware and no new dependency.
cap_bg0="$scratch/video-probe-capability-bg0"
cap_vdc="$scratch/video-probe-capability-vdc"
cap_vdcb="$scratch/video-probe-capability-vdcb"
cap_rainbow="$scratch/video-probe-capability-rainbow"
build "$cap_bg0" "$bg0_sha" "$cc"
build "$cap_vdc" "$positive_sha" "$cc"
build "$cap_vdcb" "$vdcb_sha" "$cc"
build "$cap_rainbow" "$rainbow_sha" "$cc"

capability_pair() {
    capability_name=$1
    capability_binary=$2
    capability_media=$3
    capability_first=$scratch/capability-$capability_name-1.txt
    capability_second=$scratch/capability-$capability_name-2.txt
    "$capability_binary" --layer-run "$capability_media" 200000000 120000 \
        >"$capability_first" ||
        fail "The first capability run ($capability_name) failed."
    cases=$((cases + 1))
    "$capability_binary" --layer-run "$capability_media" 200000000 120000 \
        >"$capability_second" ||
        fail "The second capability run ($capability_name) failed."
    cases=$((cases + 1))
    cmp -s "$capability_first" "$capability_second" ||
        fail "The two capability records ($capability_name) differ."
    record_is_path_free "$capability_first"
}

# The OVABOOT1 case reuses the already agreed --layer-ovb pair above.
capability_pair bg0 "$cap_bg0" "$bg0"
capability_pair vdc "$cap_vdc" "$positive"
capability_pair vdcb "$cap_vdcb" "$vdcb"
capability_pair rainbow "$cap_rainbow" "$rainbow"

capability_field() {
    sed -n "s/^$2=//p" "$1" | sed -n '1p'
}

# The frame-8 composed comparison is the composition signal: 1 means the
# unmasked frame differs from the BG0-masked entry-0 backdrop.
capability_composed() {
    sed -n 's/^frame=8 .*differs_from_masked=\([01]\).*$/\1/p' "$1"
}

capability_layer() {
    capability_layers=$(sed -n 's/^layers=//p' "$1")
    for capability_token in $capability_layers; do
        case $capability_token in
            "$2="*)
                printf '%s\n' "${capability_token#*=}"
                return 0
                ;;
        esac
    done
    printf 'missing\n'
}

[ "$(capability_field "$layer_ovb_1" visible_layer)" = king-bg0 ] ||
    fail 'The authored first screen is not the KING BG0 layer.'
[ "$(capability_composed "$layer_ovb_1")" = 1 ] ||
    fail 'The authored first screen does not compose.'
[ "$(capability_layer "$layer_ovb_1" bg0)" = 1 ] ||
    fail 'The authored first screen does not enable the BG0 layer.'
[ "$(capability_layer "$scratch/capability-bg0-1.txt" bg0)" = 1 ] ||
    fail 'The raw BG0 fixture does not enable the BG0 layer.'

for capability_name in vdc vdcb rainbow; do
    capability_record=$scratch/capability-$capability_name-1.txt
    [ "$(capability_field "$capability_record" visible_layer)" = none ] ||
        fail "The $capability_name fixture composes a visible layer."
    for frame in 8 60 120 300; do
        require_pattern "$capability_record" \
            "^frame=$frame nonblack=[0-9][0-9]* distinct_capped=[0-9][0-9]* differs_from_masked=0 stable=[01]\$"
    done
done

first_screen=$(capability_field "$layer_ovb_1" visible_layer)
first_screen_composed=$(capability_composed "$layer_ovb_1")
bg0_composed=$first_screen_composed
vdc_composed=0
if [ "$(capability_composed "$scratch/capability-vdc-1.txt")" = 1 ] ||
    [ "$(capability_composed "$scratch/capability-vdcb-1.txt")" = 1 ]; then
    vdc_composed=1
fi
rainbow_composed=$(capability_composed "$scratch/capability-rainbow-1.txt")

# The renderer is the first composed layer in the fixed order bg0, vdc,
# rainbow; the gate passes only when the first-screen layer is composed.
renderer=none
if [ "$bg0_composed" = 1 ]; then
    renderer=king-bg0
elif [ "$vdc_composed" = 1 ]; then
    renderer=vdc
elif [ "$rainbow_composed" = 1 ]; then
    renderer=rainbow
fi
gate=stop
if [ "$first_screen" = king-bg0 ] && [ "$first_screen_composed" = 1 ]; then
    gate=pass
fi

{
    printf 'preflight=capability\n'
    printf 'first-screen=%s\n' "$first_screen"
    printf 'first-screen-composed=%s\n' "$first_screen_composed"
    printf 'capability=bg0=%s vdc=%s rainbow=%s\n' \
        "$bg0_composed" "$vdc_composed" "$rainbow_composed"
    printf 'renderer=%s\n' "$renderer"
    printf 'gate=%s\n' "$gate"
} >"$scratch/capability.txt"

require_exact_line "$scratch/capability.txt" 'preflight=capability'
require_exact_line "$scratch/capability.txt" 'first-screen=king-bg0'
require_exact_line "$scratch/capability.txt" 'first-screen-composed=1'
require_exact_line "$scratch/capability.txt" 'capability=bg0=1 vdc=0 rainbow=0'
require_exact_line "$scratch/capability.txt" 'renderer=king-bg0'
require_exact_line "$scratch/capability.txt" 'gate=pass'
record_is_path_free "$scratch/capability.txt"
printf 'pass screen-preflight capability matrix\n'

printf 'pass video-probe cases=%s\n' "$cases"
printf '%s\n' '# authored video probe admission and bounded observation passed'
