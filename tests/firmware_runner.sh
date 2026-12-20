#!/bin/sh
set -eu

production=$1
authored=$2
scratch=$3
jump=$4
sysreg=$5
window=$6
backup=$7
raster=$8
select=$9
king=${10}
other_stop=${11}
drive=${12}
irq=${13}
atn=${14}
# One count per case, so the gate's pass set changes if a case is dropped.
cases=0
fixture="$scratch/authored image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"
jump_fixture="$scratch/register jump image"
sysreg_fixture="$scratch/system register image"
window_fixture="$scratch/ignored window image"
backup_fixture="$scratch/blank backup memory image"
raster_fixture="$scratch/raster poll image"
select_fixture="$scratch/encoder select image"
king_fixture="$scratch/refused KING write image"
other_stop_fixture="$scratch/other refused port image"
drive_fixture="$scratch/empty drive image"
irq_fixture="$scratch/timer interrupt image"
atn_fixture="$scratch/refused drive write image"

# Reset starts with MOVEA 0, r0, r3 and JR -0xf4. The handler executes
# MOVEA 0x1234, r0, r1 and ST.W r1, 0x40[r0].
# The halfword after them, 0x6c00, is a reserved opcode and deliberately
# unsupported.
dd if=/dev/zero of="$fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\064\022\040\334\100\000' |
    dd of="$fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null
printf '\000\154' |
    dd of="$fixture" bs=1 seek=1048328 conv=notrunc 2>/dev/null
cp "$fixture" "$wrong"
printf '\001' | dd of="$wrong" bs=1 conv=notrunc 2>/dev/null
printf '\000' >"$short"
cp "$fixture" "$oversized"
printf '\000' >>"$oversized"
mkfifo "$pipe"

# Reset builds 0xffff6000 in r5 (MOVHI 0xffff, MOVEA 0x6000) and executes
# JMP [r5]. The handler there is the same MOVEA and ST.W pair as above.
dd if=/dev/zero of="$jump_fixture" bs=1048576 count=1 2>/dev/null
printf '\240\274\377\377\245\240\000\140\005\030' |
    dd of="$jump_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\064\022\040\334\100\000' |
    dd of="$jump_fixture" bs=1 seek=1007616 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair as the first fixture. The handler moves
# 0x1235 into r1, writes it to system register 0 (EIPC, which drops bit 0),
# reads it back into r2 and stores r2 at 0x40.
dd if=/dev/zero of="$sysreg_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$sysreg_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\065\022\040\160\100\164\100\334\100\000' |
    dd of="$sysreg_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler builds 0xf8000000 in
# r2 (MOVHI), writes 0x1234 with ST.H to 6[r2], which the reference ignores,
# and then with ST.W to 0x40.
dd if=/dev/zero of="$window_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$window_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\100\274\000\370\040\240\064\022\042\324\006\000\040\334\100\000' |
    dd of="$window_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler builds 0xe8000000 in
# r2 (MOVHI), writes 3 to port 0xC80 to enable backup memory writes, stores
# 0x1234 there with ST.H, loads it back with LD.H and stores the result at
# 0x40. Backup memory is byte-wide, so only 0x34 comes back.
dd if=/dev/zero of="$backup_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$backup_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\100\274\000\350\200\240\003\000\200\364\200\014\040\240\064\022\042\324\000\000\142\304\000\000\140\334\100\000' |
    dd of="$backup_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler reads port 0x300 with
# IN.H into r1, keeps the line field with ANDI 0x3fe0, branches back to the
# read while it is zero (BE) and stores the status word at 0x40.
dd if=/dev/zero of="$raster_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$raster_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\344\000\003\101\264\340\077\370\205\040\334\100\000' |
    dd of="$raster_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler selects encoder
# register 5 (MOVEA, OUT.H to port 0x300), reads the status back with IN.H,
# keeps bits 0 to 4 with ANDI 0x1f and stores them at 0x40.
dd if=/dev/zero of="$select_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$select_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\005\000\040\364\000\003\140\344\000\003\143\264\037\000\140\334\100\000' |
    dd of="$select_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler selects the
# sub-channel control (MOVEA, OUT.H to port 0x600) and writes 2, an enable, to
# the high half of the data port 0x606, which is refused.
dd if=/dev/zero of="$king_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$king_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\010\000\040\364\000\006\100\240\002\000\100\364\006\006' |
    dd of="$king_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# The same, but register 1 of the drive: writing 2 raises ATN, which is refused
# and reports the drive command byte and ATN.
dd if=/dev/zero of="$atn_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$atn_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\001\000\040\364\000\006\100\240\002\000\100\364\004\006' |
    dd of="$atn_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# The same selection, then IN.H from port 0xE02, which is not modeled and is
# not the KING.
dd if=/dev/zero of="$other_stop_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$other_stop_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\121\000\040\364\000\006\100\344\002\016' |
    dd of="$other_stop_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler selects the drive
# (register 1 SEL set, then clear), leaves the data lines zero, sends a six byte
# test unit ready block with ACK pulses (register 1), reads the data lines of
# register 0 with IN.H and stores the status at 0x40.
dd if=/dev/zero of="$drive_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$drive_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\100\240\001\000\140\240\004\000\200\240\020\000\100\364\000\006\140\364\004\006\000\364\004\006\000\364\000\006\000\364\004\006\100\364\000\006\200\364\004\006\000\364\004\006\200\364\004\006\000\364\004\006\200\364\004\006\000\364\004\006\200\364\004\006\000\364\004\006\200\364\004\006\000\364\004\006\200\364\004\006\000\364\004\006\000\364\000\006\240\344\004\006\240\334\100\000' |
    dd of="$drive_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null

# Reset is the same MOVEA and JR pair again. The handler clears PSW (LDSR r0),
# unmasks only the timer (0x7F to port 0xE40 so the priority write is kept, 0x40
# to 0xEC0 for level 9, 0x3F to 0xE40), sets period 4 at 0xF80 and starts the
# timer with its interrupt enabled (3 to 0xF00). It then loops on LD.W 0x40[r0],
# CMP 0 and BE until the word is non-zero. The level 9 vector at 0xfffffe90
# holds STSR ECR, ST.W to 0x40, OUT.H r0 to 0xF00 and RETI.
dd if=/dev/zero of="$irq_fixture" bs=1048576 count=1 2>/dev/null
printf '\140\240\000\000\377\253\014\377' |
    dd of="$irq_fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\005\160\040\240\177\000\040\364\100\016\040\240\100\000\040\364\300\016\040\240\077\000\040\364\100\016\040\240\004\000\040\364\200\017\040\240\003\000\040\364\000\017\100\314\100\000\100\114\372\205' |
    dd of="$irq_fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null
printf '\144\164\140\334\100\000\000\364\000\017\000\144' |
    dd of="$irq_fixture" bs=1 seek=1048208 conv=notrunc 2>/dev/null

check() {
    cases=$((cases + 1))
    want_status=$1
    want_output=$2
    shift 2
    got_status=0
    "$@" >"$scratch/runner.stdout" 2>"$scratch/runner.stderr" || got_status=$?
    if [ "$got_status" -ne "$want_status" ] ||
        [ -s "$scratch/runner.stderr" ] ||
        ! printf '%s\n' "$want_output" | cmp -s - "$scratch/runner.stdout"; then
        printf 'Firmware runner expected status %s and %s, got status %s\n' \
            "$want_status" "$want_output" "$got_status" >&2
        cat "$scratch/runner.stdout" "$scratch/runner.stderr" >&2
        exit 1
    fi
}

check 0 'outcome=qualified size=1048576' "$authored" --qualify "$fixture"
check 1 'outcome=rejected-admission reason=missing' "$authored" --qualify "$scratch/missing image"
check 1 'outcome=rejected-admission reason=short' "$authored" --qualify "$short"
check 1 'outcome=rejected-admission reason=oversized' "$authored" --qualify "$oversized"
check 1 'outcome=rejected-admission reason=not-regular' "$authored" --qualify "$pipe"
check 1 'outcome=rejected-admission reason=wrong-identity' "$authored" --qualify "$wrong"
check 1 'outcome=rejected-admission reason=wrong-identity' "$production" \
    --run "$fixture" 4 5000 0xffffff08 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 0 5000 0xffffff08 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 200000001 5000 0xffffff08 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 4 120001 0xffffff08 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 4 5000 0xffffff08 0x200000 0x1234

reached='outcome=reached pc=0xffffff08 stepped-pc=0xffffff04 ram-address=0x00000040 word=0x00001234 attempts=4'
check 0 "$reached" "$authored" --run "$fixture" 4 5000 0xffffff08 0x40 0x1234
check 0 "$reached" "$authored" --run "$fixture" 4 5000 0xffffff08 0x40 0x1234
check 0 "$reached" "$authored" --run "$fixture" 4 120000 0xffffff08 0x40 0x1234
check 2 'outcome=wrong-result pc=0xffffff08 stepped-pc=0xffffff04 ram-address=0x00000040 word=0x00001234 attempts=4' \
    "$authored" --run "$fixture" 4 5000 0xffffff08 0x40 0x1235
check 0 "$reached discarded-writes=0" \
    "$authored" --count-writes --run "$fixture" 4 5000 0xffffff08 0x40 0x1234
check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff08 address=0xffffff08 opcode=0x1b attempts=5 discarded-writes=0' \
    "$authored" --count-writes --run "$fixture" 5 5000 0xffffff0a 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --count-writes --qualify "$fixture"
check 5 'outcome=host-error reason=usage' "$authored" --count-writes
check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff08 address=0xffffff08 opcode=0x1b attempts=5' \
    "$authored" --run "$fixture" 5 5000 0xffffff0a 0x40 0x1234
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff04 attempts=3' \
    "$authored" --run "$fixture" 3 5000 0xffffff08 0x40 0x1234
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff04 attempts=3 discarded-writes=0' \
    "$authored" --count-writes --run "$fixture" 3 5000 0xffffff08 0x40 0x1234

check 0 'outcome=reached pc=0xffffff04 stepped-pc=0xffffff00 ram-address=0x00000000 word=0x00000000 attempts=3' \
    "$authored" --run-prefix "$fixture" 8 250 0 0xfffffff4 0xffffff00 0xffffff04
check 2 'outcome=wrong-result reason=prefix-pc pc=0xfffffff4 stepped-pc=0xfffffff0 expected-pc=0xfffffff2 attempts=1' \
    "$authored" --run-prefix "$fixture" 8 250 0 0xfffffff2 0xffffff00 0xffffff04
check 2 'outcome=wrong-result reason=prefix-pc pc=0xfffffff4 stepped-pc=0xfffffff0 expected-pc=0xfffffff2 attempts=1 discarded-writes=0' \
    "$authored" --count-writes --run-prefix "$fixture" 8 250 0 0xfffffff2 0xffffff00 0xffffff04
check 4 'outcome=budget-exhausted limit=attempts pc=0xfffffff4 attempts=1' \
    "$authored" --run-prefix "$fixture" 1 250 0 0xfffffff4 0xffffff00 0xffffff04
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff00 attempts=2' \
    "$authored" --run-prefix "$fixture" 2 250 0 0xfffffff4 0xffffff00 0xffffff04
check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff08 address=0xffffff08 opcode=0x1b attempts=5' \
    "$authored" --run-prefix "$fixture" 5 250 0 \
    0xfffffff4 0xffffff00 0xffffff04 0xffffff08 0xffffff0a
check 5 'outcome=host-error reason=usage' "$authored" --run-prefix "$fixture" 9 250 0 0xfffffff4 0xffffff00
check 5 'outcome=host-error reason=usage' "$authored" --run-prefix "$fixture" 8 250 0 0xfffffff3 0xffffff00

check 0 'outcome=reached pc=0xffff6004 stepped-pc=0xffff6000 ram-address=0x00000000 word=0x00000000 attempts=4' \
    "$jump" --run-prefix "$jump_fixture" 8 250 0 0xfffffff4 0xfffffff8 0xffff6000 0xffff6004
check 0 'outcome=reached pc=0xffff6008 stepped-pc=0xffff6004 ram-address=0x00000040 word=0x00001234 attempts=5' \
    "$jump" --run "$jump_fixture" 5 5000 0xffff6008 0x40 0x1234
check 2 'outcome=wrong-result reason=prefix-pc pc=0xffff6000 stepped-pc=0xfffffff8 expected-pc=0xffff6002 attempts=3' \
    "$jump" --run-prefix "$jump_fixture" 8 250 0 0xfffffff4 0xfffffff8 0xffff6002 0xffff6004

check 0 'outcome=reached pc=0xffffff0c stepped-pc=0xffffff08 ram-address=0x00000040 word=0x00001234 attempts=6' \
    "$sysreg" --run "$sysreg_fixture" 6 5000 0xffffff0c 0x40 0x1234
check 2 'outcome=wrong-result pc=0xffffff0c stepped-pc=0xffffff08 ram-address=0x00000040 word=0x00001234 attempts=6' \
    "$sysreg" --run "$sysreg_fixture" 6 5000 0xffffff0c 0x40 0x1235

check 0 'outcome=reached pc=0xffffff10 stepped-pc=0xffffff0c ram-address=0x00000040 word=0x00001234 attempts=6' \
    "$window" --run "$window_fixture" 6 5000 0xffffff10 0x40 0x1234
check 0 'outcome=reached pc=0xffffff10 stepped-pc=0xffffff0c ram-address=0x00000040 word=0x00001234 attempts=6 discarded-writes=1' \
    "$window" --count-writes --run "$window_fixture" 6 5000 0xffffff10 0x40 0x1234
check 2 'outcome=wrong-result pc=0xffffff10 stepped-pc=0xffffff0c ram-address=0x00000040 word=0x00001234 attempts=6' \
    "$window" --run "$window_fixture" 6 5000 0xffffff10 0x40 0x1235

check 0 'outcome=reached pc=0xffffff1c stepped-pc=0xffffff18 ram-address=0x00000040 word=0x00000034 attempts=9' \
    "$backup" --run "$backup_fixture" 9 5000 0xffffff1c 0x40 0x34
check 2 'outcome=wrong-result pc=0xffffff1c stepped-pc=0xffffff18 ram-address=0x00000040 word=0x00000034 attempts=9' \
    "$backup" --run "$backup_fixture" 9 5000 0xffffff1c 0x40 0x1234

# Ticks: the reset pair costs 1 + 3 and each pass 3 + 1 + 3. The read first
# sees line 1 on the pass that starts at tick 1369, after 195 earlier passes:
# 2 + 195 * 3 + 4 = 591 attempts.
raster_reached='outcome=reached pc=0xffffff0e stepped-pc=0xffffff0a ram-address=0x00000040 word=0x00000020 attempts=591'
check 0 "$raster_reached" "$raster" --run "$raster_fixture" 591 5000 0xffffff0e 0x40 0x20
check 0 "$raster_reached" "$raster" --run "$raster_fixture" 591 5000 0xffffff0e 0x40 0x20
check 2 'outcome=wrong-result pc=0xffffff0e stepped-pc=0xffffff0a ram-address=0x00000040 word=0x00000020 attempts=591' \
    "$raster" --run "$raster_fixture" 591 5000 0xffffff0e 0x40 0x40
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff0a attempts=590' \
    "$raster" --run "$raster_fixture" 590 5000 0xffffff0e 0x40 0x20

check 0 'outcome=reached pc=0xffffff14 stepped-pc=0xffffff10 ram-address=0x00000040 word=0x00000005 attempts=7' \
    "$select" --run "$select_fixture" 7 5000 0xffffff14 0x40 5
check 2 'outcome=wrong-result pc=0xffffff14 stepped-pc=0xffffff10 ram-address=0x00000040 word=0x00000005 attempts=7' \
    "$select" --run "$select_fixture" 7 5000 0xffffff14 0x40 0

check 3 'outcome=guest-stop fault=unmapped-io pc=0xffffff0c address=0x00000606 opcode=0x3d register=0x08 attempts=6' \
    "$king" --run "$king_fixture" 16 5000 0xffffff20 0x40 0
check 3 'outcome=guest-stop fault=unmapped-io pc=0xffffff0c address=0x00000604 opcode=0x3d register=0x01 drive-command=0x00 atn=1 attempts=6' \
    "$atn" --run "$atn_fixture" 16 5000 0xffffff20 0x40 0
check 3 'outcome=guest-stop fault=unmapped-io pc=0xffffff08 address=0x00000e02 opcode=0x39 attempts=5' \
    "$other_stop" --run "$other_stop_fixture" 16 5000 0xffffff20 0x40 0

check 0 'outcome=reached pc=0xffffff60 stepped-pc=0xffffff5c ram-address=0x00000040 word=0x00000002 attempts=26' \
    "$drive" --run "$drive_fixture" 26 5000 0xffffff60 0x40 2
check 2 'outcome=wrong-result pc=0xffffff60 stepped-pc=0xffffff5c ram-address=0x00000040 word=0x00000002 attempts=26' \
    "$drive" --run "$drive_fixture" 26 5000 0xffffff60 0x40 0

# Ticks: the reset pair costs 4 and the eleven setup instructions 1 each, so the
# OUT.H that starts the timer begins at tick 14, after 12 earlier attempts, and
# the 4 * 15 = 60 tick period ends at tick 74. Loop pass k (from 0) starts at
# tick 15 + 7k (LD.W 3, CMP 1, BE taken 3). Pass 8 loads at tick 71 and the
# next step starts at tick 74, so entry is attempt 13 + 8 * 3 + 2 = 39. The
# handler is four attempts (to 43). RETI returns to the CMP, which still sees
# zero (CMP, BE: 45), and the next pass (LD.W, CMP, BE: 48) leaves the loop.
irq_reached='outcome=reached pc=0xffffff32 stepped-pc=0xffffff30 ram-address=0x00000040 word=0x0000fe90 attempts=48'
check 0 "$irq_reached" "$irq" --run "$irq_fixture" 48 5000 0xffffff32 0x40 0xfe90
check 0 "$irq_reached" "$irq" --run "$irq_fixture" 48 5000 0xffffff32 0x40 0xfe90
check 2 'outcome=wrong-result pc=0xffffff32 stepped-pc=0xffffff30 ram-address=0x00000040 word=0x0000fe90 attempts=48' \
    "$irq" --run "$irq_fixture" 48 5000 0xffffff32 0x40 0xfea0
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff30 attempts=47' \
    "$irq" --run "$irq_fixture" 47 5000 0xffffff32 0x40 0xfe90

if [ "${OVADRIVE_SANITIZED:-}" = 1 ]; then
    printf 'pass sanitized-firmware-runner cases=%s\n' "$cases"
else
    printf 'pass firmware-runner cases=%s\n' "$cases"
fi
printf '%s\n' '# firmware admission and bounded cold-reset replay passed'
