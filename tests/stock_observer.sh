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

sources='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_disc.c src/ovadrive_sha256.c tools/stock-observer.c'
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

# refusal WANT_STATUS WANT_LINE RECORD COMMAND...: run from the scratch root,
# require the exact status and the single-line stdout, and require RECORD (an
# absolute path, empty for none) was not created.
refusal() {
    refusal_want_status=$1
    refusal_line=$2
    refusal_record=$3
    shift 3
    refusal_status=0
    (cd "$root" && "$@") >"$scratch/stock-refusal.stdout" \
        2>"$scratch/stock-refusal.stderr" || refusal_status=$?
    if [ "$refusal_status" -ne "$refusal_want_status" ] ||
        [ -s "$scratch/stock-refusal.stderr" ] ||
        ! printf '%s\n' "$refusal_line" |
            cmp -s - "$scratch/stock-refusal.stdout"; then
        printf 'A stock observer refusal expected status %s and %s, got status %s\n' \
            "$refusal_want_status" "$refusal_line" "$refusal_status" >&2
        cat "$scratch/stock-refusal.stdout" "$scratch/stock-refusal.stderr" >&2
        exit 1
    fi
    if [ -n "$refusal_record" ] && [ -e "$refusal_record" ]; then
        printf 'A refused stock run created its record file.\n' >&2
        exit 1
    fi
}

# Fixtures that need no firmware bytes: the size and identity checks refuse
# before a valid image is ever run.
short_image="$scratch/short image"
oversized_image="$scratch/oversized image"
non_regular_image="$scratch/non-regular image"
stranger_image="$scratch/stranger image"
printf '\000' >"$short_image"
dd if=/dev/zero of="$oversized_image" bs=1048577 count=1 2>/dev/null
mkfifo "$non_regular_image"
dd if=/dev/zero of="$stranger_image" bs=1048576 count=1 2>/dev/null

# Containment: each record path is refused before the firmware is read, with no
# file created. The final-component symlink points outside .local.
ln -s "$scratch/outside-target.txt" "$root/.local/link.txt"
refusal 2 'outcome=host-error reason=path' "$root/out.txt" \
    "$observer" --expected-sha256 "$expected" --record "$root/out.txt" \
    "$OVADRIVE_QUALIFIED_BIOS"
refusal 2 'outcome=host-error reason=path' "$scratch/outside.txt" \
    "$observer" --expected-sha256 "$expected" --record "$scratch/outside.txt" \
    "$OVADRIVE_QUALIFIED_BIOS"
refusal 2 'outcome=host-error reason=path' "$root/.local/missing/out.txt" \
    "$observer" --expected-sha256 "$expected" \
    --record .local/missing/out.txt "$OVADRIVE_QUALIFIED_BIOS"
refusal 2 'outcome=host-error reason=path' "$scratch/outside-target.txt" \
    "$observer" --expected-sha256 "$expected" --record .local/link.txt \
    "$OVADRIVE_QUALIFIED_BIOS"

# Admission: the five refusal reasons, each with no record created.
refusal 1 'outcome=rejected-admission reason=missing' \
    "$root/.local/admission.txt" "$observer" --expected-sha256 "$expected" \
    --record .local/admission.txt "$scratch/missing image"
refusal 1 'outcome=rejected-admission reason=short' "$root/.local/admission.txt" \
    "$observer" --expected-sha256 "$expected" \
    --record .local/admission.txt "$short_image"
refusal 1 'outcome=rejected-admission reason=oversized' \
    "$root/.local/admission.txt" "$observer" --expected-sha256 "$expected" \
    --record .local/admission.txt "$oversized_image"
refusal 1 'outcome=rejected-admission reason=not-regular' \
    "$root/.local/admission.txt" "$observer" --expected-sha256 "$expected" \
    --record .local/admission.txt "$non_regular_image"
refusal 1 'outcome=rejected-admission reason=wrong-identity' \
    "$root/.local/admission.txt" "$observer" --expected-sha256 "$expected" \
    --record .local/admission.txt "$stranger_image"

# Usage: a missing digest, and digests of the wrong length or shape, refuse
# before admission.
digest63=$(printf '%s' "$expected" | cut -c1-63)
digest65="${expected}0"
digest_upper=$(printf '%64s' '' | tr ' ' 'A')
digest_nonhex=$(printf '%64s' '' | tr ' ' 'z')
refusal 2 'outcome=host-error reason=usage' "$root/.local/usage.txt" \
    "$observer" --record .local/usage.txt "$OVADRIVE_QUALIFIED_BIOS"
for bad_digest in "$digest63" "$digest65" "$digest_upper" "$digest_nonhex"; do
    refusal 2 'outcome=host-error reason=usage' "$root/.local/usage.txt" \
        "$observer" --expected-sha256 "$bad_digest" \
        --record .local/usage.txt "$OVADRIVE_QUALIFIED_BIOS"
done

# The sanitized subset covers admission, containment and usage only; the real
# stock boot stays unsanitized under its own 120-second bound.
asan_observer="$scratch/stock-observer-sanitized"
$clang -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc $sources \
    -fsanitize=address,undefined -fno-sanitize-recover=all \
    -fno-omit-frame-pointer -o "$asan_observer"
asan() {
    env ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
        UBSAN_OPTIONS=halt_on_error=1 "$@"
}
refusal 2 'outcome=host-error reason=usage' "$root/.local/asan.txt" \
    asan "$asan_observer" --record .local/asan.txt "$OVADRIVE_QUALIFIED_BIOS"
refusal 1 'outcome=rejected-admission reason=short' "$root/.local/asan.txt" \
    asan "$asan_observer" --expected-sha256 "$expected" \
    --record .local/asan.txt "$short_image"
refusal 1 'outcome=rejected-admission reason=oversized' "$root/.local/asan.txt" \
    asan "$asan_observer" --expected-sha256 "$expected" \
    --record .local/asan.txt "$oversized_image"
refusal 1 'outcome=rejected-admission reason=wrong-identity' \
    "$root/.local/asan.txt" asan "$asan_observer" \
    --expected-sha256 "$expected" --record .local/asan.txt "$stranger_image"
refusal 2 'outcome=host-error reason=path' "$root/out.txt" \
    asan "$asan_observer" --expected-sha256 "$expected" \
    --record "$root/out.txt" "$OVADRIVE_QUALIFIED_BIOS"
refusal 2 'outcome=host-error reason=path' "$root/.local/missing/out.txt" \
    asan "$asan_observer" --expected-sha256 "$expected" \
    --record .local/missing/out.txt "$OVADRIVE_QUALIFIED_BIOS"

printf '%s\n' '# stock observer reproduced, mutated and bounded the derived record'
