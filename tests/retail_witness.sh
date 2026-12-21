#!/bin/sh
# The retail admission witness. It builds the probe once into a project-named
# scratch directory and proves the redacted admission rung on synthetic cues:
# a single-track MODE1/2352 image and a valid two-track cue are admitted, and an
# audio-only cue is refused with the typed token, and no record carries a path.
# It never touches retail media and prints no path.
# Usage: tests/retail_witness.sh [--sanitized]
set -eu

sanitized=no
case "${1:-}" in
    '') ;;
    --sanitized) sanitized=yes ;;
    *)
        printf 'usage: %s [--sanitized]\n' "$0" >&2
        exit 2
        ;;
esac
[ "$#" -le 1 ] || {
    printf 'usage: %s [--sanitized]\n' "$0" >&2
    exit 2
}

root=$(git rev-parse --show-toplevel)
cd "$root"

# One fixed synthetic sentinel. It is planted in a scratch directory name, a
# cue's FILE token and an image's user bytes, and must never appear in the
# probe output, the package or the notes. It is never a real title, path or
# hash.
sentinel=retail-sentinel-planted-6b1d

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-retail.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

probe=$scratch/video-probe
if [ "$sanitized" = yes ]; then
    compiler=${CLANG:-clang}
    flags='-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -Isrc'
else
    compiler=${CC:-cc}
    flags='-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc'
fi
# The flag word is intentionally unquoted so the compiler receives each flag.
# shellcheck disable=SC2086
"$compiler" $flags \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_disc.c \
    src/ovadrive_media.c src/ovadrive_sha256.c tools/video-probe.c -o "$probe"

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}

# capture OUTPUT ARGS...: run the probe with stdout and stderr in one file and
# return its status. The sanitizer environment applies only to the sanitized
# build, and every child runs under it.
capture() {
    capture_output=$1
    shift
    capture_status=0
    if [ "$sanitized" = yes ]; then
        ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 \
            UBSAN_OPTIONS=halt_on_error=1 \
            "$probe" "$@" >"$capture_output" 2>&1 || capture_status=$?
    else
        "$probe" "$@" >"$capture_output" 2>&1 || capture_status=$?
    fi
    return "$capture_status"
}

# A synthetic single-track MODE1/2352 cue: one 2352-byte sector with the sync
# pattern, the mode byte at offset 15 and zero user bytes.
write_sector() {
    sector_path=$1
    {
        printf '\000\377\377\377\377\377\377\377\377\377\377\000'
        dd if=/dev/zero bs=1 count=3 2>/dev/null
        printf '\001'
        dd if=/dev/zero bs=1 count=2336 2>/dev/null
    } >"$sector_path"
}

mkdir "$scratch/single"
write_sector "$scratch/single/disc.bin"
printf 'FILE "disc.bin" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n' \
    >"$scratch/single/disc.cue"

single_status=0
capture "$scratch/single.out" --retail-admit "$scratch/single/disc.cue" ||
    single_status=$?
[ "$single_status" -eq 0 ] ||
    fail 'The single-track cue was not admitted.'
grep -qxF 'probe=retail' "$scratch/single.out" ||
    fail 'The admitted record is missing probe=retail.'
grep -qxF 'rung=loads' "$scratch/single.out" ||
    fail 'The admitted record is missing rung=loads.'
grep -qxF 'outcome=admitted' "$scratch/single.out" ||
    fail 'The admitted record is missing outcome=admitted.'
grep -Eq '^sectors=[0-9][0-9]*$' "$scratch/single.out" ||
    fail 'The admitted record is missing a sectors= line.'
if grep -q '/' "$scratch/single.out"; then
    fail 'The admitted record carries a path.'
fi
printf 'pass retail-admit-positive\n'

mkdir "$scratch/two-track"
write_sector "$scratch/two-track/audio.bin"
write_sector "$scratch/two-track/data.bin"
printf 'FILE "audio.bin" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nFILE "data.bin" BINARY\nTRACK 02 MODE1/2352\nINDEX 01 00:00:00\n' \
    >"$scratch/two-track/disc.cue"

two_status=0
capture "$scratch/two-track.out" --retail-admit "$scratch/two-track/disc.cue" ||
    two_status=$?
[ "$two_status" -eq 0 ] ||
    fail 'The valid two-track cue was not admitted.'
grep -qxF 'probe=retail' "$scratch/two-track.out" ||
    fail 'The two-track record is missing probe=retail.'
grep -qxF 'rung=loads' "$scratch/two-track.out" ||
    fail 'The two-track record is missing rung=loads.'
grep -qxF 'outcome=admitted' "$scratch/two-track.out" ||
    fail 'The two-track record is missing outcome=admitted.'
grep -Eq '^sectors=[0-9][0-9]*$' "$scratch/two-track.out" ||
    fail 'The two-track record is missing a sectors= line.'
if grep -q '/' "$scratch/two-track.out"; then
    fail 'The two-track record carries a path.'
fi
printf 'pass retail-admit-two-track\n'

mkdir "$scratch/audio-only"
write_sector "$scratch/audio-only/disc.bin"
printf 'FILE "disc.bin" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n' \
    >"$scratch/audio-only/disc.cue"

audio_status=0
capture "$scratch/audio-only.out" --retail-admit "$scratch/audio-only/disc.cue" ||
    audio_status=$?
[ "$audio_status" -eq 1 ] ||
    fail 'The audio-only cue was not refused with the refusal status.'
grep -qxF 'probe=retail' "$scratch/audio-only.out" ||
    fail 'The audio-only record is missing probe=retail.'
grep -qxF 'rung=none' "$scratch/audio-only.out" ||
    fail 'The audio-only record is missing rung=none.'
grep -qxF 'outcome=rejected-admission' "$scratch/audio-only.out" ||
    fail 'The audio-only record is missing outcome=rejected-admission.'
grep -qxF 'refusal=disc-mode-audio' "$scratch/audio-only.out" ||
    fail 'The audio-only cue did not report refusal=disc-mode-audio.'
if grep -q '/' "$scratch/audio-only.out"; then
    fail 'The audio-only record carries a path.'
fi
printf 'pass retail-admit-audio-only\n'

# The sentinel case: the token is in the scratch directory name, the cue's FILE
# token and the image's user bytes. The admitted record must carry none of it.
sentinel_dir=$scratch/${sentinel}-directory
mkdir "$sentinel_dir"
write_sector "$sentinel_dir/${sentinel}.bin"
printf '%s' "$sentinel" |
    dd of="$sentinel_dir/${sentinel}.bin" bs=1 seek=16 conv=notrunc 2>/dev/null
printf 'FILE "%s.bin" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n' \
    "$sentinel" >"$sentinel_dir/${sentinel}.cue"

sentinel_status=0
capture "$scratch/sentinel.out" --retail-admit "$sentinel_dir/${sentinel}.cue" ||
    sentinel_status=$?
[ "$sentinel_status" -eq 0 ] ||
    fail 'The sentinel fixture was not admitted, so the record was not proven.'
grep -qxF 'outcome=admitted' "$scratch/sentinel.out" ||
    fail 'The sentinel fixture did not reach outcome=admitted.'
if grep -Fq "$sentinel" "$scratch/sentinel.out"; then
    fail 'The planted sentinel escaped into the retail record.'
fi
printf 'pass retail-sentinel-record\n'

# notes_scan ROOT: fail if the sentinel appears in the package or the notes.
notes_scan() {
    notes_root=$1
    for notes_path in README.md RELEASE-NOTES.md docs packaging; do
        [ -e "$notes_root/$notes_path" ] || continue
        if [ -d "$notes_root/$notes_path" ]; then
            if grep -rFq -e "$sentinel" "$notes_root/$notes_path"; then
                return 1
            fi
        elif grep -Fq -e "$sentinel" "$notes_root/$notes_path"; then
            return 1
        fi
    done
    return 0
}

if notes_scan "$root"; then
    :
else
    fail 'The planted sentinel appears in the package or the notes.'
fi
printf 'pass retail-sentinel-notes\n'

# Prove the notes scan can fail: a scratch copy of the package and notes with
# the sentinel appended to its release notes must be rejected.
planted_tree=$scratch/notes-planted
mkdir "$planted_tree"
cp -R README.md RELEASE-NOTES.md docs packaging "$planted_tree"/
printf '\n%s\n' "$sentinel" >>"$planted_tree/RELEASE-NOTES.md"
if notes_scan "$planted_tree"; then
    fail 'The notes scan accepted a planted sentinel.'
fi
printf 'pass retail-notes-planted\n'

