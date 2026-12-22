#!/bin/sh
# One version axis: the tag, VERSION, the top changelog heading and the notes
# file must agree. Every violation prints "version-axis=<rule>" to stderr and
# exits 1. A missing changelog is a typed skip before the release PR and a
# failure at publish (--require-changelog), because the release PR creates it.
#
# ROOT (default .) is the tree to read; the grammar comes from tools/version.sh
# beside this script. --tag TAG compares against v$VERSION.
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
. "$script_dir/version.sh"

root=${ROOT:-.}

tag=
require_changelog=0
while [ "$#" -gt 0 ]; do
    case $1 in
        --tag)
            [ "$#" -ge 2 ] || { printf 'version-axis=usage\n' >&2; exit 2; }
            tag=$2
            shift 2
            ;;
        --tag=*)
            tag=${1#--tag=}
            [ -n "$tag" ] || { printf 'version-axis=usage\n' >&2; exit 2; }
            shift
            ;;
        --require-changelog)
            require_changelog=1
            shift
            ;;
        *)
            printf 'version-axis=usage\n' >&2
            exit 2
            ;;
    esac
done

axis_rule() {
    printf 'version-axis=%s\n' "$1" >&2
    exit 1
}

version=$(version_read "$root")
printf '%s\n' "$version" | grep -Eq "$ovadrive_version_regex" ||
    axis_rule version-file

if [ -n "$tag" ]; then
    [ "$tag" = "v$version" ] || axis_rule tag
fi

[ -f "$root/RELEASE-NOTES.md" ] || axis_rule notes
escaped=$(printf '%s' "$version" | sed 's/\./\\./g')
# The trailing boundary accepts sentence punctuation: a period directly after
# the version is a terminator, but a digit (or another dot followed by a digit)
# still rejects 0.6.0 inside 0.6.01 or 0.6.0.1.
grep -Eq "(^|[^0-9A-Za-z.])${escaped}([^0-9.]|\.[^0-9]|\.\$|\$)" \
    "$root/RELEASE-NOTES.md" || axis_rule notes

changelog=${CHANGELOG_FILE:-CHANGELOG.md}
case $changelog in
    /*) changelog_path=$changelog ;;
    *) changelog_path=$root/$changelog ;;
esac
if [ ! -f "$changelog_path" ]; then
    if [ "$require_changelog" -eq 1 ]; then
        axis_rule changelog
    fi
    printf '%s\n' 'version-axis=skipped no-changelog'
    exit 0
fi

# The first "##" heading that carries a MAJOR.MINOR[.PATCH] version, bracketed
# or bare, must equal VERSION. The candidate token is extracted generically and
# validated against the one grammar from tools/version.sh, so the parser carries
# no second copy of the version shape.
top=
for token in $(sed -n 's/^##[[:space:]][[:space:]]*\[\{0,1\}\([^][:space:]()]*\).*/\1/p' \
    "$changelog_path"); do
    if printf '%s\n' "$token" | grep -Eq "$ovadrive_version_regex"; then
        top=$token
        break
    fi
done
[ -n "$top" ] || axis_rule changelog
[ "$top" = "$version" ] || axis_rule changelog

exit 0
