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

# notes-updatable: every three-part version sits where release-please's generic
# updater rewrites it, and is rewritten correctly. The updater touches only an
# annotated line or a line inside an annotated block, replaces only the first
# version on a line, and reads a following "-suffix" or "+suffix" as part of
# that version. A marker of any other scope rewrites something else, so it is
# refused too.
awk -v version="$version" '
    function check(annotated,    rest, found, literal) {
        rest = $0
        while (match(rest, /[0-9]+[.][0-9]+[.][0-9]+/)) {
            literal = substr(rest, RSTART, RLENGTH)
            rest = substr(rest, RSTART + RLENGTH)
            found++
            if (!annotated || found > 1 || literal != version ||
                rest ~ /^([-+]|[.][0-9])/)
                bad = 1
        }
    }
    /x-release-please-(start-)?(major|minor|patch|version-date|date)/ { bad = 1 }
    /x-release-please-version/ { check(1); next }
    block { check(1); if ($0 ~ /x-release-please-end/) block = 0; next }
    { check(0); if ($0 ~ /x-release-please-start-version/) block = 1 }
    END { exit (bad || block) ? 1 : 0 }
' RELEASE-NOTES.md || rule notes-updatable

# notes-archive-name: the download command composes the archive filename from
# the version= line. The expected shape comes from the helper, with this
# repository's version replaced by the shell variable, so no second filename
# literal lives here.
own_version=$(version_read "$script_dir/..")
name=$(sh "$script_dir/archive-name.sh") || rule notes-archive-name
prefix=${name%%"$own_version"*}
shape=$prefix'${version}'${name#*"$own_version"}

# count_fixed TEXT: how many times TEXT occurs in the notes.
count_fixed() {
    awk -v needle="$1" '
        {
            rest = $0
            while ((at = index(rest, needle)) > 0) {
                count++
                rest = substr(rest, at + length(needle))
            }
        }
        END { print count + 0 }
    ' RELEASE-NOTES.md
}

# Every mention of the filename prefix belongs to the composed shape.
shapes=$(count_fixed "$shape")
[ "$shapes" -gt 0 ] && [ "$(count_fixed "$prefix")" -eq "$shapes" ] ||
    rule notes-archive-name
sed 's/^[[:space:]]*//; s/[[:space:]]*$//' RELEASE-NOTES.md |
    grep -Fxq "version=$version" || rule notes-archive-name

exit 0
