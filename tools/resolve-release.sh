#!/bin/sh
# Resolve the unattended release train's target and print one block of
# key=value lines on stdout.
#
# The train starts from a completed `Release please` run on main (the draft is
# resolved by id) or from an explicit recovery dispatch carrying tag, sha and
# release id. The resolver refuses any ref other than main, any draft that is
# not the single match, any tag that is absent or points elsewhere, any commit
# whose VERSION disagrees with the tag, any commit that is not on origin/main,
# and any commit that a different published release already targets. When the
# current tag is already published it is either an unchanged no-op (latest) or
# a published-prerelease re-run. It never creates, moves or deletes a tag and
# never prints a token, path or private value.
#
# Environment: EVENT, GH (default gh), REPO, DISPATCH_TAG, DISPATCH_SHA,
# DISPATCH_RELEASE_ID, DRY_RUN, GITHUB_REF, TRIGGER_BRANCH, TRIGGER_CONCLUSION,
# and RELEASE_ROOT (default: the git toplevel; the tree whose VERSION is read).
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=${RELEASE_ROOT:-$(git rev-parse --show-toplevel)}
. "$script_dir/version.sh"

gh=${GH:-gh}
event=${EVENT:-}
repo=${REPO:-${GITHUB_REPOSITORY:-}}
dispatch_tag=${DISPATCH_TAG:-}
dispatch_sha=${DISPATCH_SHA:-}
dispatch_release_id=${DISPATCH_RELEASE_ID:-}
dry_run=${DRY_RUN:-false}
github_ref=${GITHUB_REF:-}
trigger_branch=${TRIGGER_BRANCH:-}
trigger_conclusion=${TRIGGER_CONCLUSION:-}

version=$(version_read "$root")

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-release-resolve.XXXXXX")
cleanup() { rm -rf "$scratch"; }
trap cleanup EXIT HUP INT TERM

# refuse RULE: print a typed rule to stderr and exit 1. A refusal is read-only.
refuse() {
    printf 'release=%s\n' "$1" >&2
    exit 1
}

# no_op STATE: a successful no-op prints the block and exits 0.
no_op() {
    printf 'proceed=false\nrelease=%s\n' "$1"
    exit 0
}

# emit TAG SHA ID STATE DRY: the resolved block.
emit() {
    printf 'proceed=true\n'
    printf 'tag=%s\n' "$1"
    printf 'sha=%s\n' "$2"
    printf 'release_id=%s\n' "$3"
    printf 'release_state=%s\n' "$4"
    printf 'dry_run=%s\n' "$5"
    exit 0
}

is_sha() {
    case ${1:-} in
        '' | *[!0-9a-f]*) return 1 ;;
    esac
    [ "${#1}" -eq 40 ]
}

# tag_commit TAG: the commit the tag resolves to, or failure when absent.
tag_commit() {
    git rev-parse "$1^{commit}" 2>/dev/null
}

# list_releases: write id, tag_name, draft, target_commitish and prerelease per
# line, so the preflight can reason about published releases without a second
# call. Read-only.
list_releases() {
    "$gh" api "repos/$repo/releases?per_page=100" >"$scratch/releases.json" \
        2>/dev/null || refuse list-failed
    python3 -I - "$scratch/releases.json" >"$scratch/releases.tsv" \
        <<'PY' || refuse list-failed
import json
import sys

try:
    with open(sys.argv[1]) as handle:
        data = json.load(handle)
except (OSError, ValueError):
    sys.exit(2)
if not isinstance(data, list):
    sys.exit(2)
for release in data:
    if not isinstance(release, dict):
        continue
    print("\t".join([
        str(release.get("id", "")),
        str(release.get("tag_name", "")),
        "true" if release.get("draft") is True else "false",
        str(release.get("target_commitish", "") or ""),
        "true" if release.get("prerelease") is True else "false",
    ]))
PY
}

# release_draft ID: print true or false for one release, refusing when absent.
release_draft() {
    "$gh" api "repos/$repo/releases/$1" >"$scratch/release.json" \
        2>/dev/null || refuse release-not-found
    python3 -I - "$scratch/release.json" <<'PY'
import json
import sys

try:
    with open(sys.argv[1]) as handle:
        release = json.load(handle)
except (OSError, ValueError):
    sys.exit(2)
if not isinstance(release, dict):
    sys.exit(2)
print("true" if release.get("draft") is True else "false")
PY
}

# commit_already_released TAG SHA: refuse when a different published release's
# tag already resolves to SHA, so the same commit is never released twice. A tag
# that cannot be resolved locally is skipped, never assumed.
commit_already_released() {
    conflict=$(awk -F '\t' -v tag="$1" \
        '$3 == "false" && $2 != tag { print $2 }' "$scratch/releases.tsv" |
        while IFS= read -r other_tag; do
            [ -n "$other_tag" ] || continue
            other_sha=$(tag_commit "$other_tag") || continue
            if [ "$other_sha" = "$2" ]; then
                printf '%s\n' "$other_tag"
            fi
        done)
    [ -z "$conflict" ] || refuse commit-already-released
}

# check_common TAG SHA: the tag exists and points at SHA, SHA's own VERSION
# matches the tag, and SHA is an ancestor of origin/main. The tag is never
# created, moved or deleted here.
check_common() {
    check_tag=$1
    check_sha=$2
    tag_sha=$(tag_commit "$check_tag") || refuse no-tag
    [ "$tag_sha" = "$check_sha" ] || refuse tag-moved
    value=$(git show "$check_sha:VERSION" 2>/dev/null) || value=
    [ "v$value" = "$check_tag" ] || refuse tag-version-mismatch
    git merge-base --is-ancestor "$check_sha" origin/main || refuse not-on-main
}

case $event in
    workflow_run)
        [ "$trigger_branch" = main ] || no_op skipped-trigger
        [ "$trigger_conclusion" = success ] || no_op skipped-trigger
        tag="v$version"
        list_releases
        draft_count=$(awk -F '\t' -v tag="$tag" \
            '$2 == tag && $3 == "true" { count++ } END { print count + 0 }' \
            "$scratch/releases.tsv")
        [ "$draft_count" -le 1 ] || refuse ambiguous-draft
        if [ "$draft_count" -eq 1 ]; then
            release_id=$(awk -F '\t' -v tag="$tag" \
                '$2 == tag && $3 == "true" { print $1 }' "$scratch/releases.tsv")
            commitish=$(awk -F '\t' -v tag="$tag" \
                '$2 == tag && $3 == "true" { print $4 }' "$scratch/releases.tsv")
            if is_sha "$commitish"; then
                sha=$commitish
            else
                sha=$(tag_commit "$tag") || refuse no-tag
            fi
            commit_already_released "$tag" "$sha"
            check_common "$tag" "$sha"
            emit "$tag" "$sha" "$release_id" draft false
        fi
        published_count=$(awk -F '\t' -v tag="$tag" \
            '$2 == tag && $3 == "false" { count++ } END { print count + 0 }' \
            "$scratch/releases.tsv")
        [ "$published_count" -ne 0 ] || no_op no-draft
        published_prerelease=$(awk -F '\t' -v tag="$tag" \
            '$2 == tag && $3 == "false" { print $5 }' "$scratch/releases.tsv" |
            sed -n '1p')
        published_id=$(awk -F '\t' -v tag="$tag" \
            '$2 == tag && $3 == "false" { print $1 }' "$scratch/releases.tsv" |
            sed -n '1p')
        sha=$(tag_commit "$tag") || refuse no-tag
        if [ "$published_prerelease" = true ]; then
            commit_already_released "$tag" "$sha"
            check_common "$tag" "$sha"
            emit "$tag" "$sha" "$published_id" published-prerelease false
        fi
        no_op unchanged
        ;;
    workflow_dispatch)
        [ "$github_ref" = refs/heads/main ] || refuse refused-ref
        [ -n "$dispatch_tag" ] || refuse refused-inputs
        [ -n "$dispatch_sha" ] || refuse refused-inputs
        [ -n "$dispatch_release_id" ] || refuse refused-inputs
        is_sha "$dispatch_sha" || refuse bad-sha
        # The id is printed into the block, where a line break would add a key.
        case $dispatch_release_id in
            *[!0-9]*) refuse bad-release-id ;;
        esac
        list_releases
        draft=$(release_draft "$dispatch_release_id") || refuse release-not-found
        [ "$draft" = true ] || refuse already-published
        commit_already_released "$dispatch_tag" "$dispatch_sha"
        check_common "$dispatch_tag" "$dispatch_sha"
        emit "$dispatch_tag" "$dispatch_sha" "$dispatch_release_id" draft "$dry_run"
        ;;
    *)
        refuse refused-event
        ;;
esac
