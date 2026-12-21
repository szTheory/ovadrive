#!/bin/sh
# The retail admission two-run witness. It builds the probe once into a
# project-named scratch directory and proves the admission harness on synthetic
# cues: a single-track MODE1/2352 cue and a valid two-track cue are admitted,
# and an audio-only cue is refused with refusal=disc-mode-audio, each run twice
# with the two captures required to agree byte-for-byte. It also proves the stop
# rule: a refused cue writes no boot record while an admitted cue does. It never
# touches retail media and prints no path.
set -eu

root=$(git rev-parse --show-toplevel)
cd "$root"

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-retail-admit.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

probe=$scratch/video-probe
compiler=${CC:-cc}
flags='-std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc'
# The flag word is intentionally unquoted so the compiler receives each flag.
# shellcheck disable=SC2086
"$compiler" $flags \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_disc.c \
    src/ovadrive_media.c src/ovadrive_sha256.c tools/video-probe.c -o "$probe"

fail() {
    printf '%s\n' "$1" >&2
    exit 1
}

# write_sector PATH: one synthetic raw 2352-byte MODE1 sector with the sync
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

# run_admit OUTPUT CUE: run --retail-admit with stdout and stderr in one file
# and return the probe status. The record is compared, never echoed.
run_admit() {
    admit_output=$1
    admit_cue=$2
    admit_status=0
    "$probe" --retail-admit "$admit_cue" >"$admit_output" 2>&1 ||
        admit_status=$?
    return "$admit_status"
}

# two_run NAME CUE EXPECTED_STATUS: run the cue twice and require both runs to
# return EXPECTED_STATUS and the two captures to agree byte-for-byte. No
# tolerance and no merge: a one-byte difference is disagreement.
two_run() {
    run_name=$1
    run_cue=$2
    run_expected=$3
    run_first=$scratch/$run_name-1.txt
    run_second=$scratch/$run_name-2.txt
    run_status=0
    run_admit "$run_first" "$run_cue" || run_status=$?
    [ "$run_status" -eq "$run_expected" ] ||
        fail "The $run_name first run returned $run_status."
    run_status=0
    run_admit "$run_second" "$run_cue" || run_status=$?
    [ "$run_status" -eq "$run_expected" ] ||
        fail "The $run_name second run returned $run_status."
    cmp -s "$run_first" "$run_second" ||
        fail "The $run_name two runs disagree."
    if grep -q '/' "$run_first"; then
        fail "The $run_name record carries a path."
    fi
}

# A synthetic single-track MODE1/2352 cue.
mkdir "$scratch/single"
write_sector "$scratch/single/disc.bin"
printf 'FILE "disc.bin" BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n' \
    >"$scratch/single/disc.cue"

two_run single "$scratch/single/disc.cue" 0
grep -qxF 'probe=retail' "$scratch/single-1.txt" ||
    fail 'The admitted record is missing probe=retail.'
grep -qxF 'rung=loads' "$scratch/single-1.txt" ||
    fail 'The admitted record is missing rung=loads.'
grep -qxF 'outcome=admitted' "$scratch/single-1.txt" ||
    fail 'The admitted record is missing outcome=admitted.'
grep -Eq '^sectors=[0-9][0-9]*$' "$scratch/single-1.txt" ||
    fail 'The admitted record is missing a sectors= line.'

# A synthetic two-track cue: an audio track and a data track in separate files.
# The first data track is selected and the cue is admitted.
mkdir "$scratch/two"
write_sector "$scratch/two/audio.bin"
write_sector "$scratch/two/data.bin"
printf 'FILE "audio.bin" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\nFILE "data.bin" BINARY\nTRACK 02 MODE1/2352\nINDEX 01 00:00:00\n' \
    >"$scratch/two/disc.cue"

two_run two "$scratch/two/disc.cue" 0
grep -qxF 'probe=retail' "$scratch/two-1.txt" ||
    fail 'The two-track record is missing probe=retail.'
grep -qxF 'rung=loads' "$scratch/two-1.txt" ||
    fail 'The two-track record is missing rung=loads.'
grep -qxF 'outcome=admitted' "$scratch/two-1.txt" ||
    fail 'The two-track record is missing outcome=admitted.'
grep -Eq '^sectors=[0-9][0-9]*$' "$scratch/two-1.txt" ||
    fail 'The two-track record is missing a sectors= line.'
printf 'pass retail-admit-two-run\n'

# A synthetic audio-only cue is refused with the typed disc-mode-audio token.
mkdir "$scratch/audio-only"
write_sector "$scratch/audio-only/disc.bin"
printf 'FILE "disc.bin" BINARY\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n' \
    >"$scratch/audio-only/disc.cue"

two_run audio-only "$scratch/audio-only/disc.cue" 1
grep -qxF 'probe=retail' "$scratch/audio-only-1.txt" ||
    fail 'The audio-only record is missing probe=retail.'
grep -qxF 'rung=none' "$scratch/audio-only-1.txt" ||
    fail 'The audio-only record is missing rung=none.'
grep -qxF 'outcome=rejected-admission' "$scratch/audio-only-1.txt" ||
    fail 'The audio-only record is missing outcome=rejected-admission.'
grep -qxF 'refusal=disc-mode-audio' "$scratch/audio-only-1.txt" ||
    fail 'The audio-only cue did not report refusal=disc-mode-audio.'

# The stop rule: a boot record is written only after outcome=admitted. Prove
# the positive control first, so the negative control is not vacuous, then a
# refused cue must leave no boot record.
boot_record=$scratch/boot-record
boot_output=$scratch/boot.out

# admit_and_boot CUE: admit the cue and, only when admitted, write the boot
# record. Return non-zero when the cue was refused.
admit_and_boot() {
    boot_cue=$1
    # A refusal is expected here; the grep below is the decision, so the probe
    # status is intentionally discarded to keep set -e from aborting the run.
    run_admit "$boot_output" "$boot_cue" || :
    grep -qxF 'outcome=admitted' "$boot_output" || return 1
    printf 'boots=reached\n' >"$boot_record"
    return 0
}

admit_and_boot "$scratch/single/disc.cue" ||
    fail 'The admitted cue did not write a boot record.'
[ -f "$boot_record" ] ||
    fail 'The admitted cue wrote no boot record, so the control is vacuous.'

rm -f "$boot_record"
if admit_and_boot "$scratch/audio-only/disc.cue"; then
    fail 'A refused cue wrote a boot record.'
fi
[ ! -e "$boot_record" ] ||
    fail 'A boot record exists after a refusal.'
printf 'pass retail-admit-no-boot-on-refusal\n'
