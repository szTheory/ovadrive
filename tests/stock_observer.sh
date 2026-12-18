#!/bin/sh
# The tracked stock observer's harness. Without a qualified BIOS it skips with
# one outcome line and status 6, a status distinct from pass and fail; it never
# prints the path. With OVADRIVE_QUALIFIED_BIOS naming a qualified 1 MiB image
# it builds the observer from the three machine sources and records the derived
# first frame below a scratch root, so the checkout is never written. The gate
# owns the stock-observer= line; this harness prints no such line.
# Usage: tests/stock_observer.sh <cc> <clang> <scratch>
set -eu

cc=$1
clang=$2
scratch=$3

# The skip contract comes before any build. tools/check.sh owns the
# stock-observer= line, so the gate emits exactly one.
if [ -z "${OVADRIVE_QUALIFIED_BIOS:-}" ]; then
    printf 'outcome=skipped reason=no-qualified-bios\n'
    exit 6
fi

sources='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/stock-observer.c'
root="$scratch/stock observer root"
observer="$scratch/stock-observer"

mkdir "$root" "$root/.local"

$cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    $sources -o "$observer"

digest() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

expected=$(digest "$OVADRIVE_QUALIFIED_BIOS")

# run_unmasked TAG RECORD: one fresh observer process writing RECORD from the
# scratch root. Status 0 and a final outcome=recorded line are required.
run_unmasked() {
    run_tag=$1
    run_output=$2
    run_status=0
    (cd "$root" && "$observer" --expected-sha256 "$expected" \
        --record "$run_output" "$OVADRIVE_QUALIFIED_BIOS") \
        >"$scratch/stock-$run_tag.stdout" 2>"$scratch/stock-$run_tag.stderr" ||
        run_status=$?
    if [ "$run_status" -ne 0 ] || [ -s "$scratch/stock-$run_tag.stderr" ] ||
        ! tail -n 1 "$scratch/stock-$run_tag.stdout" |
            grep -qx 'outcome=recorded'; then
        printf 'The stock observer %s run expected status 0 and outcome=recorded, got status %s\n' \
            "$run_tag" "$run_status" >&2
        cat "$scratch/stock-$run_tag.stdout" \
            "$scratch/stock-$run_tag.stderr" >&2
        exit 1
    fi
}

# Two independent cold boots, as separate processes into separate record
# files. The record has no path, timestamp or host-dependent value, so a byte
# diff is the strongest agreement check.
run_unmasked run-1 .local/run-1.txt
run_unmasked run-2 .local/run-2.txt
cmp -s "$root/.local/run-1.txt" "$root/.local/run-2.txt" || {
    printf '%s\n' 'The two stock cold-boot records differ.' >&2
    exit 1
}

# The record shape: all thirteen keys exactly once.
for key in bg0_enabled bg0_draw_priority_nonzero bg0_microprogram_enabled \
    bg0_mode_is_16m_linear bg0_size_valid bg0_vce_priority_visible \
    bg0_simple_eligible nonuniform_pixels frame_equals_backdrop \
    masked_frame_equals_backdrop frame_width frame_height non_black_pixels; do
    [ "$(grep -c "^$key=" "$root/.local/run-1.txt")" -eq 1 ] || {
        printf 'The stock record does not carry %s exactly once.\n' \
            "$key" >&2
        exit 1
    }
done

# The count invariants: both counts are bounded by the composed window, and
# the frame equals the backdrop exactly when no pixel is non-uniform.
field() {
    sed -n "s/^$1=//p" "$root/.local/run-1.txt"
}
record_width=$(field frame_width)
record_height=$(field frame_height)
nonblack=$(field non_black_pixels)
nonuniform=$(field nonuniform_pixels)
equals_backdrop=$(field frame_equals_backdrop)
[ "$record_width" -gt 0 ] && [ "$record_height" -gt 0 ] || {
    printf '%s\n' 'The stock record carries a zero frame dimension.' >&2
    exit 1
}
window=$((record_width * record_height))
if [ "$nonblack" -gt "$window" ] || [ "$nonuniform" -gt "$window" ]; then
    printf '%s\n' 'The stock record counts exceed the composed window.' >&2
    exit 1
fi
if [ "$nonuniform" -eq 0 ]; then
    [ "$equals_backdrop" -eq 1 ] || {
        printf '%s\n' 'A uniform frame is not reported as equal to the backdrop.' >&2
        exit 1
    }
else
    [ "$equals_backdrop" -eq 0 ] || {
        printf '%s\n' 'A non-uniform frame is reported as equal to the backdrop.' >&2
        exit 1
    }
fi

# The BG0-masked mutation: the masked primary equals its own masked backdrop,
# so the record differs, carries the mutation fields and deterministically ends
# blocked on bg0-still-uniform after the record is written. Status 5 is the
# mutation mode's expected outcome, never a failure.
mask_status=0
(cd "$root" && "$observer" --bg0-masked --expected-sha256 "$expected" \
    --record .local/masked.txt "$OVADRIVE_QUALIFIED_BIOS") \
    >"$scratch/stock-masked.stdout" 2>"$scratch/stock-masked.stderr" ||
    mask_status=$?
if [ "$mask_status" -ne 5 ] || [ -s "$scratch/stock-masked.stderr" ] ||
    ! tail -n 1 "$scratch/stock-masked.stdout" |
        grep -qx 'outcome=blocked reason=bg0-still-uniform'; then
    printf 'The BG0-masked run expected status 5 and outcome=blocked reason=bg0-still-uniform, got status %s\n' \
        "$mask_status" >&2
    cat "$scratch/stock-masked.stdout" "$scratch/stock-masked.stderr" >&2
    exit 1
fi
! cmp -s "$root/.local/run-1.txt" "$root/.local/masked.txt" || {
    printf '%s\n' 'The BG0-masked record did not differ from the stock record.' >&2
    exit 1
}
for pair in nonuniform_pixels=0 frame_equals_backdrop=1 \
    masked_frame_equals_backdrop=1 bg0_simple_eligible=1; do
    grep -qx "$pair" "$root/.local/masked.txt" || {
        printf 'The BG0-masked record lacks %s.\n' "$pair" >&2
        exit 1
    }
done

# Idempotency: re-running into the same record path leaves bytes identical to
# the other cold boot.
run_unmasked run-1-again .local/run-1.txt
cmp -s "$root/.local/run-1.txt" "$root/.local/run-2.txt" || {
    printf '%s\n' 'Re-running into the same record path changed the bytes.' >&2
    exit 1
}

printf '%s\n' '# stock observer reproduced, mutated and bounded the derived record'
