#!/bin/sh
set -eu

production=$1
authored=$2
scratch=$3
fixture="$scratch/authored image"
wrong="$scratch/modified image"
short="$scratch/short image"
oversized="$scratch/oversized image"
pipe="$scratch/non-regular image"

# Reset JR -0xf0, then MOVEA 0x1234, r0, r1 and ST.W r1, 0x40[r0].
# The next zero halfword is deliberately unsupported.
dd if=/dev/zero of="$fixture" bs=1048576 count=1 2>/dev/null
printf '\377\253\020\377' |
    dd of="$fixture" bs=1 seek=1048560 conv=notrunc 2>/dev/null
printf '\040\240\064\022\040\334\100\000' |
    dd of="$fixture" bs=1 seek=1048320 conv=notrunc 2>/dev/null
cp "$fixture" "$wrong"
printf '\001' | dd of="$wrong" bs=1 conv=notrunc 2>/dev/null
printf '\000' >"$short"
cp "$fixture" "$oversized"
printf '\000' >>"$oversized"
mkfifo "$pipe"

check() {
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
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 4 5001 0xffffff08 0x40 0x1234
check 5 'outcome=host-error reason=usage' "$authored" --run "$fixture" 4 5000 0xffffff08 0x200000 0x1234

reached='outcome=reached pc=0xffffff08 stepped-pc=0xffffff04 ram-address=0x00000040 word=0x00001234 attempts=3'
check 0 "$reached" "$authored" --run "$fixture" 3 5000 0xffffff08 0x40 0x1234
check 0 "$reached" "$authored" --run "$fixture" 3 5000 0xffffff08 0x40 0x1234
check 2 'outcome=wrong-result pc=0xffffff08 stepped-pc=0xffffff04 ram-address=0x00000040 word=0x00001234 attempts=3' \
    "$authored" --run "$fixture" 3 5000 0xffffff08 0x40 0x1235
check 3 'outcome=guest-stop fault=unsupported-opcode pc=0xffffff08 address=0xffffff08 attempts=4' \
    "$authored" --run "$fixture" 4 5000 0xffffff0a 0x40 0x1234
check 4 'outcome=budget-exhausted limit=attempts pc=0xffffff04 attempts=2' \
    "$authored" --run "$fixture" 2 5000 0xffffff08 0x40 0x1234

printf '%s\n' '# firmware admission and bounded cold-reset replay passed'
