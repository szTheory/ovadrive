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

status=0
(cd "$root" && "$observer" --expected-sha256 "$expected" \
    --record .local/run-1.txt "$OVADRIVE_QUALIFIED_BIOS") \
    >"$scratch/stock-run-1.stdout" 2>"$scratch/stock-run-1.stderr" ||
    status=$?
if [ "$status" -ne 0 ] || [ -s "$scratch/stock-run-1.stderr" ] ||
    ! tail -n 1 "$scratch/stock-run-1.stdout" | grep -qx 'outcome=recorded' ||
    [ ! -s "$root/.local/run-1.txt" ]; then
    printf 'The stock observer expected status 0 and outcome=recorded, got status %s\n' \
        "$status" >&2
    cat "$scratch/stock-run-1.stdout" "$scratch/stock-run-1.stderr" >&2
    exit 1
fi

printf '%s\n' '# stock observer recorded the derived first frame'
