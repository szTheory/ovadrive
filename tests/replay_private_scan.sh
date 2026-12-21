#!/bin/sh
# The v0.6 replay privacy scan. It reads the private authority record at run
# time and fails if a retail title variant, the cue filename, a disc-specific
# path component, a cue-sha256 fragment or the volume label appears in a
# tracked file. This script contains no real value and echoes none.
#
# Usage:
#   tests/replay_private_scan.sh <authority-record>
#   tests/replay_private_scan.sh --control
#
# --control runs only planted controls on scratch Git repositories: one planted
# sentinel per class must make the scan fail for that class, a clean repository
# must pass, and an empty or partial record must fail closed.
set -eu

usage() {
    printf 'usage: %s <authority-record>|--control\n' "$0" >&2
    exit 2
}

# read_field FILE KEY: the first value for a key, never echoed by the caller.
read_field() {
    sed -n "s/^$2=//p" "$1" | head -n 1
}

# scan_record RECORD REPO [BASELINE]: fail if any sentinel derived from RECORD
# appears in a tracked file of REPO. The path class skips a component already
# present in BASELINE (default REPO) as generic. The scan fails closed: a record
# missing a required value is unscannable, not clean.
scan_record() {
    for scan_key in title cue cue-sha256; do
        scan_value=$(read_field "$1" "$scan_key")
        if [ -z "$scan_value" ]; then
            printf 'replay-private-scan=empty-record field=%s\n' "$scan_key" >&2
            return 2
        fi
    done
    scan_repo=$2
    scan_baseline=${3:-$2}
    # The generic skip is meaningful only against a distinct baseline tree. When
    # the baseline is the scanned tree itself (the real private scan), every
    # disc-specific component is scanned directly: a component that leaked into
    # the tracked tree must fail, not be skipped as generic.
    if [ -n "${3:-}" ] && [ "$scan_baseline" != "$scan_repo" ]; then
        scan_skip_generic=1
    else
        scan_skip_generic=0
    fi
    scan_title=$(read_field "$1" title)
    scan_cue=$(read_field "$1" cue)
    scan_digest=$(read_field "$1" cue-sha256)
    scan_volume=$(read_field "$1" volume-label)

    scan_list=$(mktemp "${TMPDIR:-/tmp}/ovadrive-replay-scan.XXXXXX")
    printf 'title\t%s\n' "$scan_title" >>"$scan_list"
    printf 'title\t%s\n' "$(printf '%s' "$scan_title" | tr 'A-Z' 'a-z')" \
        >>"$scan_list"
    printf 'cue\t%s\n' "$(basename "$scan_cue")" >>"$scan_list"
    printf 'digest\t%s\n' "$scan_digest" >>"$scan_list"
    printf 'digest\t%s\n' "$(printf '%s' "$scan_digest" | cut -c1-8)" \
        >>"$scan_list"
    printf 'digest\t%s\n' "$(printf '%s' "$scan_digest" | cut -c1-16)" \
        >>"$scan_list"
    if [ -n "$scan_volume" ]; then
        printf 'volume\t%s\n' "$scan_volume" >>"$scan_list"
    fi

    # Only the disc-specific directory components below the first .local/
    # segment are scanned; the generic .local and harness-owned components are
    # excluded, and a component already in the baseline tree is skipped.
    scan_cue_dir=$(dirname "$scan_cue")
    case $scan_cue_dir in
        */.local/*) scan_tail=${scan_cue_dir#*/.local/} ;;
        *) scan_tail= ;;
    esac
    old_ifs=$IFS
    IFS=/
    for scan_part in $scan_tail; do
        case $scan_part in
            '' | . | .local | replay | staged | authority) continue ;;
        esac
        if [ "$scan_skip_generic" -eq 1 ] &&
            (cd "$scan_baseline" && git grep -F -q -e "$scan_part" -- .) \
                2>/dev/null; then
            printf 'replay-private-scan=skipped-generic field=path\n' >&2
            continue
        fi
        printf 'path\t%s\n' "$scan_part" >>"$scan_list"
    done
    IFS=$old_ifs

    while IFS='	' read -r scan_class scan_value; do
        [ -n "$scan_value" ] || continue
        scan_status=0
        (cd "$scan_repo" && git grep -F -q -e "$scan_value" -- .) ||
            scan_status=$?
        case $scan_status in
            0)
                printf 'replay-private-scan=failed field=%s\n' \
                    "$scan_class" >&2
                rm -f "$scan_list"
                return 1
                ;;
            1) ;;
            *)
                printf 'replay-private-scan=error field=%s\n' \
                    "$scan_class" >&2
                rm -f "$scan_list"
                return 2
                ;;
        esac
    done <"$scan_list"
    rm -f "$scan_list"
    return 0
}

control() {
    scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-replay-scan-control.XXXXXX")
    trap 'rm -rf "$scratch"' EXIT HUP INT TERM
    # A hook's GIT_DIR or GIT_INDEX_FILE must not leak into the scratch repos.
    # shellcheck disable=SC2046
    unset $(git rev-parse --local-env-vars)

    planted_title=PlantedTitle9C2E4A
    planted_title_lower=plantedtitle9c2e4a
    planted_cue_name=planted-cue-4f7b.cue
    planted_path=planted-disc-path-8a1d
    planted_digest=0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef
    planted_digest8=$(printf '%s' "$planted_digest" | cut -c1-8)
    planted_volume=planted-volume-2c9e
    planted_cue=/tmp/ovadrive-control/.local/$planted_path/$planted_cue_name
    planted_record=$scratch/planted-record
    printf 'title=%s\ncue=%s\ncue-sha256=%s\nvolume-label=%s\n' \
        "$planted_title" "$planted_cue" "$planted_digest" \
        "$planted_volume" >"$planted_record"

    clean_repo=$scratch/clean-repo
    git init -q "$clean_repo"
    printf 'authored notes\n' >"$clean_repo/notes.txt"
    git -C "$clean_repo" add notes.txt
    git -C "$clean_repo" -c user.name=control \
        -c user.email=control@example.invalid commit -qm 'clean'

    # control_case NAME FIELD VALUE: plant VALUE in its own tracked file and
    # require the scan to fail for FIELD. The clean repo is the generic-path
    # baseline, so a planted disc-specific component is never skipped.
    control_case() {
        control_name=$1
        control_field=$2
        control_value=$3
        control_repo=$scratch/leak-$control_name
        git init -q "$control_repo"
        printf 'authored notes\n' >"$control_repo/notes.txt"
        printf 'leaked %s\n' "$control_value" >"$control_repo/leak.txt"
        git -C "$control_repo" add notes.txt leak.txt
        git -C "$control_repo" -c user.name=control \
            -c user.email=control@example.invalid commit -qm "planted $control_name"
        control_status=0
        scan_record "$planted_record" "$control_repo" "$clean_repo" \
            >"$scratch/$control_name.out" 2>"$scratch/$control_name.err" ||
            control_status=$?
        if [ "$control_status" -ne 1 ] ||
            ! grep -Fq "field=$control_field" "$scratch/$control_name.err"; then
            printf 'The replay privacy scan did not reject a planted %s.\n' \
                "$control_name" >&2
            exit 1
        fi
        printf 'pass replay-private-scan-planted-%s\n' "$control_name"
    }

    control_case title title "$planted_title_lower"
    control_case cue cue "$planted_cue_name"
    control_case path path "$planted_path"
    control_case digest digest "$planted_digest8"
    control_case volume volume "$planted_volume"

    # The complete planted record scans clean on the clean repository.
    clean_status=0
    scan_record "$planted_record" "$clean_repo" "$clean_repo" \
        >"$scratch/clean.out" 2>"$scratch/clean.err" || clean_status=$?
    if [ "$clean_status" -ne 0 ]; then
        printf 'The replay privacy scan rejected a clean tree (status %s).\n' \
            "$clean_status" >&2
        exit 1
    fi
    printf 'pass replay-private-scan-clean\n'

    # Fail closed: an empty record and a record missing any required field must
    # be refused with the typed token, never reported clean.
    empty_record=$scratch/empty-record
    : >"$empty_record"
    empty_status=0
    scan_record "$empty_record" "$clean_repo" "$clean_repo" \
        >"$scratch/empty.out" 2>"$scratch/empty.err" || empty_status=$?
    if [ "$empty_status" -ne 2 ]; then
        printf 'The replay privacy scan did not fail closed on an empty record (status %s).\n' \
            "$empty_status" >&2
        exit 1
    fi
    for missing_key in title cue cue-sha256; do
        partial_record=$scratch/partial-$missing_key
        {
            [ "$missing_key" = title ] ||
                printf 'title=%s\n' "$planted_title"
            [ "$missing_key" = cue ] ||
                printf 'cue=%s\n' "$planted_cue"
            [ "$missing_key" = cue-sha256 ] ||
                printf 'cue-sha256=%s\n' "$planted_digest"
            printf 'volume-label=%s\n' "$planted_volume"
        } >"$partial_record"
        partial_status=0
        scan_record "$partial_record" "$clean_repo" "$clean_repo" \
            >"$scratch/partial.out" 2>"$scratch/partial.err" ||
            partial_status=$?
        if [ "$partial_status" -ne 2 ] ||
            ! grep -Fq "empty-record field=$missing_key" \
                "$scratch/partial.err"; then
            printf 'The replay privacy scan accepted a record missing %s (status %s).\n' \
                "$missing_key" "$partial_status" >&2
            exit 1
        fi
    done
    printf 'pass replay-private-scan-fail-closed\n'
}

case "${1:-}" in
    --control)
        [ "$#" -eq 1 ] || usage
        control
        ;;
    '')
        usage
        ;;
    *)
        [ "$#" -eq 1 ] || usage
        [ -f "$1" ] || {
            printf 'replay-private-scan=missing-record\n' >&2
            exit 2
        }
        scan_record "$1" "$(git rev-parse --show-toplevel)" || exit $?
        printf 'replay-private-scan=clean\n'
        ;;
esac
