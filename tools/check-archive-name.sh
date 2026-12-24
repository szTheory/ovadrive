#!/bin/sh
# Offline single-source check for the archive name.
#
# Usage: check-archive-name.sh [ROOT]
#
# Scans the tracked shell and Python files under tools/ and the tracked
# workflows under .github/workflows/ for an archive file name that carries the
# literal `ovadrive-preview-` followed by a version or the old `linux-x86_64`
# segment. A hit outside the one helper and this check fails with a stable
# `archive-name=second-literal` on stderr and exit 1. Comment-only lines are
# ignored, and an upload-artifact `name:` line is exempt so an artifact label
# cannot trip the rule. ROOT defaults to `.` so a witness can plant a defect in
# a scratch copy.
set -eu

ROOT=${1:-.}
root=$(CDPATH='' cd -- "$ROOT" && pwd)

fail() {
    printf 'archive-name=%s\n' "$1" >&2
    exit 1
}

# Archive file names only: the versioned shape and the old unversioned literal.
pattern='ovadrive-preview-([0-9]|linux-x86_64)[A-Za-z0-9._-]*\.tar\.gz'

if [ -e "$root/.git" ]; then
    files=$(cd "$root" && git ls-files 'tools/*.sh' 'tools/*.py' '.github/workflows/*')
else
    files=$(cd "$root" && ls tools/*.sh tools/*.py .github/workflows/* 2>/dev/null || :)
fi

for file in $files; do
    case $file in
        tools/archive-name.sh | tools/check-archive-name.sh) continue ;;
    esac
    [ -f "$root/$file" ] || continue
    hits=$(grep -nE "$pattern" "$root/$file" 2>/dev/null || :)
    [ -n "$hits" ] || continue
    hits=$(printf '%s\n' "$hits" | grep -vE '^[0-9]+:[[:space:]]*#' || :)
    case $file in
        .github/workflows/*)
            hits=$(printf '%s\n' "$hits" | grep -vE '^[0-9]+:[[:space:]]*name:' || :)
            ;;
    esac
    [ -z "$hits" ] || fail second-literal
done
