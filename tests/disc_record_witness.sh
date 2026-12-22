#!/bin/sh
# Synthetic harness for tools/disc-record.c.
#
# Usage: tests/disc_record_witness.sh RECORD-TOOL MATRIX-ROOT
#
# The matrix root is the directory tools/make-disc-matrix.c wrote. Every record
# is checked for exactly the six key names, an allowed bucket and the absence of
# a title, digest, cue or path key, so the counts-only contract is proven
# without any retail media. The one-sector case proves an admitted cue with a
# failed data read cannot report data_read.
set -eu

usage() {
    printf 'usage: %s RECORD-TOOL MATRIX-ROOT\n' "$0" >&2
    exit 2
}

[ "$#" -eq 2 ] || usage
record_tool=$1
matrix_root=$2
[ -x "$record_tool" ] || {
    printf 'disc-record-witness=missing-tool\n' >&2
    exit 1
}
[ -d "$matrix_root" ] || {
    printf 'disc-record-witness=missing-root\n' >&2
    exit 1
}

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-disc-record.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

allowed_keys='admitted
count_in_range
data_read
magic_match
sectors_bucket
start_nonzero'

# check_record NAME CUE WANT_STATUS WANT_LINE: run the tool and assert the exit
# status, the single line, the exact record and the counts-only key set.
check_record() {
    check_name=$1
    check_cue=$2
    check_want_status=$3
    check_want_line=$4
    check_out=$scratch/$check_name.json
    check_err=$scratch/$check_name.err
    check_status=0
    "$record_tool" "$check_cue" >"$check_out" 2>"$check_err" || check_status=$?
    if [ "$check_status" -ne "$check_want_status" ]; then
        cat "$check_err" >&2
        printf 'disc-record %s exited %s, expected %s.\n' \
            "$check_name" "$check_status" "$check_want_status" >&2
        exit 1
    fi
    if [ "$(wc -l <"$check_out")" -ne 1 ]; then
        printf 'disc-record %s did not print exactly one line.\n' \
            "$check_name" >&2
        exit 1
    fi
    if ! grep -qxF "$check_want_line" "$check_out"; then
        printf 'disc-record %s did not print the expected record.\n' \
            "$check_name" >&2
        cat "$check_out" >&2
        exit 1
    fi
    check_keys=$(sed -e 's/^{//' -e 's/}$//' "$check_out" |
        tr ',' '\n' | sed 's/:.*//' | tr -d '"' | LC_ALL=C sort -u)
    if [ "$check_keys" != "$allowed_keys" ]; then
        printf 'disc-record %s did not carry exactly the six keys.\n' \
            "$check_name" >&2
        printf '%s\n' "$check_keys" >&2
        exit 1
    fi
    if ! grep -Eq '"sectors_bucket":"(0|1-99|100-999|1000-9999|10000\+|none)"' \
        "$check_out"; then
        printf 'disc-record %s did not carry an allowed bucket.\n' \
            "$check_name" >&2
        exit 1
    fi
    for check_private in title sha256 disc-id cue path; do
        if grep -Fq "\"$check_private\":" "$check_out"; then
            printf 'disc-record %s carried a private key.\n' \
                "$check_name" >&2
            exit 1
        fi
    done
}

check_record positive "$matrix_root/audio-first-infile-pregap/disc.cue" 0 \
    '{"admitted":true,"data_read":true,"magic_match":true,"start_nonzero":true,"count_in_range":true,"sectors_bucket":"1-99"}'
check_record failed-read "$matrix_root/record-one-sector/disc.cue" 1 \
    '{"admitted":true,"data_read":false,"magic_match":true,"start_nonzero":false,"count_in_range":false,"sectors_bucket":"1-99"}'
check_record out-of-range "$matrix_root/record-count-out-of-range/disc.cue" 0 \
    '{"admitted":true,"data_read":true,"magic_match":true,"start_nonzero":false,"count_in_range":false,"sectors_bucket":"1-99"}'
check_record audio-only "$matrix_root/record-audio-only/disc.cue" 2 \
    '{"admitted":false,"data_read":false,"magic_match":false,"start_nonzero":false,"count_in_range":false,"sectors_bucket":"none"}'

printf 'pass disc-record-synthetic\n'
printf 'pass disc-record-failed-read\n'
