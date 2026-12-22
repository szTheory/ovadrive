#!/bin/sh
set -eu

# Enforce the tracked release body. Every rule prints a stable
# "notes-rule=<name>" to stderr and exits 1, so a planted control can assert
# both the failure and which rule fired. An optional ROOT argument lets the
# gate run the same rules against a scratch tree.
# The version grammar lives in one place. Resolve this script's directory
# before changing into ROOT, then source the helper by absolute path so a
# scratch ROOT needs no copy of it.
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=${1:-$(git rev-parse --show-toplevel)}
cd "$root"
. "$script_dir/version.sh"

rule() {
    printf 'notes-rule=%s\n' "$1" >&2
    exit 1
}

# notes-file: the tracked body exists and is non-empty.
[ -f RELEASE-NOTES.md ] && [ -s RELEASE-NOTES.md ] || rule notes-file

# notes-authored: the body states the authored-content scope.
grep -qi 'authored content only' RELEASE-NOTES.md || rule notes-authored

# notes-stock-claim: the body makes no stock-claim phrase. This is a narrow
# denylist, not a ban on the word stock, so an honest sentence about pending
# reference-firmware support still passes.
! grep -Eqi 'stock[[:space:]-]+(video|imagery|image|frame|screenshot|footage|photo|art|capture)' \
    RELEASE-NOTES.md || rule notes-stock-claim

# notes-version: the body names the package version. The first VERSION line
# must be present and MAJOR.MINOR[.PATCH] before it reaches the pattern, so a
# missing or empty value cannot match anything. The pattern's leading boundary
# is start-of-line or one character outside [0-9A-Za-z.], so a v-prefixed or
# digit-adjacent mention of an earlier version cannot satisfy it; the trailing
# boundary accepts a sentence period but still rejects a digit or a dot followed
# by a digit, so 0.1 cannot match inside 0.1.1 or 0.1.0.
version=$(version_read "$root")
printf '%s\n' "$version" | grep -Eq "$ovadrive_version_regex" ||
    rule notes-version
escaped=$(printf '%s' "$version" | sed 's/\./\\./g')
grep -Eq "(^|[^0-9A-Za-z.])${escaped}([^0-9.]|\.[^0-9]|\.\$|\$)" \
    RELEASE-NOTES.md || rule notes-version

exit 0
