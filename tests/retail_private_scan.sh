#!/bin/sh
# The real-value privacy scan. It reads the private authority record at run
# time and fails if the title, image directory or image digest appears in any
# tracked file. This script contains no real title, path or hash.
#
# Usage:
#   tests/retail_private_scan.sh <authority-record>
#   tests/retail_private_scan.sh --control
#
# --control runs only planted controls on scratch Git repositories: a planted
# title in a tracked file must make the scan fail, and a clean repository must
# make it pass. Both prove the scan can fail before it is trusted on the real
# tree.
set -eu

usage() {
    printf 'usage: %s <authority-record>|--control\n' "$0" >&2
    exit 2
}

# read_field FILE KEY: the first value for a key, never echoed by the caller.
read_field() {
    sed -n "s/^$2=//p" "$1" | head -n 1
}

# scan_record RECORD REPO: fail if any private value appears in a tracked file
# of REPO. git grep reads tracked content only, so ignored private trees are
# not scanned.
scan_record() {
    scan_record_file=$1
    scan_record_repo=$2
    for scan_key in title image-dir image-sha256; do
        scan_value=$(read_field "$scan_record_file" "$scan_key")
        [ -n "$scan_value" ] || continue
        scan_status=0
        (cd "$scan_record_repo" && git grep -F -q -e "$scan_value" -- .) ||
            scan_status=$?
        case $scan_status in
            0)
                printf 'retail-private-scan=failed field=%s\n' "$scan_key" >&2
                return 1
                ;;
            1) ;;
            *)
                printf 'retail-private-scan=error field=%s\n' "$scan_key" >&2
                return 2
                ;;
        esac
    done
    return 0
}

control() {
    scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-retail-scan.XXXXXX")
    trap 'rm -rf "$scratch"' EXIT HUP INT TERM
    # A hook's GIT_DIR or GIT_INDEX_FILE must not leak into the scratch repos.
    # shellcheck disable=SC2046
    unset $(git rev-parse --local-env-vars)

    planted_title=planted-title-9c2e4a
    planted_dir=planted-image-dir-4f7b
    planted_digest=0000000000000000000000000000000000000000000000000000000000000000
    planted_record=$scratch/planted-record
    printf 'title=%s\nimage-dir=%s\nimage-sha256=%s\n' \
        "$planted_title" "$planted_dir" "$planted_digest" >"$planted_record"

    # The planted repository carries the title in a tracked file.
    planted_repo=$scratch/planted-repo
    git init -q "$planted_repo"
    printf 'authored notes\n' >"$planted_repo/notes.txt"
    printf 'leaked %s\n' "$planted_title" >"$planted_repo/leak.txt"
    git -C "$planted_repo" add notes.txt leak.txt
    git -C "$planted_repo" -c user.name=control \
        -c user.email=control@example.invalid commit -qm 'planted'
    planted_status=0
    scan_record "$planted_record" "$planted_repo" || planted_status=$?
    if [ "$planted_status" -ne 1 ]; then
        printf 'The privacy scan accepted a planted title (status %s).\n' \
            "$planted_status" >&2
        exit 1
    fi
    printf 'pass retail-private-scan-planted\n'

    # A clean repository carries none of the private values.
    clean_repo=$scratch/clean-repo
    git init -q "$clean_repo"
    printf 'authored notes\n' >"$clean_repo/notes.txt"
    git -C "$clean_repo" add notes.txt
    git -C "$clean_repo" -c user.name=control \
        -c user.email=control@example.invalid commit -qm 'clean'
    clean_status=0
    scan_record "$planted_record" "$clean_repo" || clean_status=$?
    if [ "$clean_status" -ne 0 ]; then
        printf 'The privacy scan rejected a clean tree (status %s).\n' \
            "$clean_status" >&2
        exit 1
    fi
    printf 'pass retail-private-scan-clean\n'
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
            printf 'retail-private-scan=missing-record\n' >&2
            exit 2
        }
        scan_record "$1" "$(git rev-parse --show-toplevel)" || exit $?
        printf 'retail-private-scan=clean\n'
        ;;
esac
