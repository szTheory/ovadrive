#!/bin/sh
# Verify an archive's build provenance with `gh attestation verify`.
#
# Usage: verify-attestation.sh ARCHIVE
#
# Reads REPO (the owner/name to verify against) and GH (default `gh`). A
# missing or empty archive is refused with attestation=missing before any gh
# call. Success prints attestation=ok; a failed verification prints
# attestation=failed on stderr and exits 1. No token and no path is printed.
set -eu

if [ "$#" -ne 1 ]; then
    printf 'attestation=usage\n' >&2
    exit 2
fi

archive=$1
[ -n "$archive" ] && [ -s "$archive" ] || {
    printf 'attestation=missing\n' >&2
    exit 1
}

repo=${REPO:-}
[ -n "$repo" ] || {
    printf 'attestation=repo\n' >&2
    exit 1
}
gh=${GH:-gh}

if ! "$gh" attestation verify "$archive" --repo "$repo" >/dev/null 2>&1; then
    printf 'attestation=failed\n' >&2
    exit 1
fi
printf 'attestation=ok\n'
