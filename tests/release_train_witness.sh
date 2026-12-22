#!/bin/sh
# Stub-gh witness for the unattended release train's resolver, leg verifier and
# workflow lint.
#
# It needs no GitHub access and no network. The stub `gh` records every call and
# answers from fixture files. Each refusal is asserted to make no mutating call.
# The resolver runs against a scratch git repository with its own tag and
# origin/main, so ancestry, tag and VERSION checks are exercised on real git
# without touching this checkout.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
resolve=$root/tools/resolve-release.sh
legs=$root/tools/verify-legs.sh
lint=$root/tools/check-release-workflow.sh
scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-release-train-witness.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

fail() {
    printf 'release-train-witness: %s\n' "$1" >&2
    exit 1
}

pass() { printf 'pass %s\n' "$1"; }

# --- stub gh -------------------------------------------------------------
stub=$scratch/gh
cat >"$stub" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >>"$STUB_LOG"
case $1 in
    api) shift ;;
    *) printf 'stub gh: unexpected command\n' >&2; exit 2 ;;
esac
path=${1:-}
case $path in
    *"/releases?per_page=100") cat "$STUB_DIR/releases.json" ;;
    *"/releases/"*) cat "$STUB_DIR/release.json" ;;
    *) printf 'stub gh: unexpected path\n' >&2; exit 2 ;;
esac
STUB
chmod +x "$stub"

# scenario NAME: a fresh stub directory with empty fixtures and an empty log.
scenario() {
    stub_dir=$scratch/stub-$1
    rm -rf "$stub_dir"
    mkdir -p "$stub_dir"
    stub_log=$stub_dir/calls
    : >"$stub_log"
    write_releases '[]'
    write_release '{"draft":true}'
}
write_releases() { printf '%s\n' "$1" >"$stub_dir/releases.json"; }
write_release() { printf '%s\n' "$1" >"$stub_dir/release.json"; }

# --- resolver harness ----------------------------------------------------
current_repo=
run_resolver() {
    run_status=0
    run_output=$(cd "$current_repo" && env RELEASE_ROOT="$current_repo" \
        GH="$stub" REPO=example.invalid/ovadrive STUB_DIR="$stub_dir" \
        STUB_LOG="$stub_log" "$@" sh "$resolve" 2>&1) || run_status=$?
}

expect_status() {
    [ "$run_status" -eq "$1" ] ||
        fail "expected status $1, got $run_status: $run_output"
}

expect_line() {
    printf '%s\n' "$run_output" | grep -qx -- "$1" ||
        fail "expected line '$1', got: $run_output"
}

no_mutation() {
    if grep -Eq -- '-X (POST|PUT|DELETE)| release (create|edit|upload|delete)' \
        "$stub_log"; then
        fail "$1 made a mutating call"
    fi
}

# --- scratch git repositories -------------------------------------------
# make_repo NAME: one commit with VERSION 0.6.0 on a scratch repo, printed.
make_repo() {
    repo=$scratch/$1
    git init -q "$repo"
    git -C "$repo" config user.name witness
    git -C "$repo" config user.email witness@example.invalid
    printf '0.6.0\n' >"$repo/VERSION"
    printf 'content\n' >"$repo/content"
    git -C "$repo" add VERSION content
    git -C "$repo" -c commit.gpgsign=false commit -qm 'release'
    printf '%s' "$repo"
}

main_repo=$(make_repo main)
main_sha=$(git -C "$main_repo" rev-parse HEAD)
git -C "$main_repo" tag v0.6.0 "$main_sha"
git -C "$main_repo" update-ref refs/remotes/origin/main "$main_sha"

draft_fixture="[{\"id\":11,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"$main_sha\"}]"

# A matching draft on main resolves to the draft's id and exact SHA.
scenario draft-resolved
write_releases "$draft_fixture"
current_repo=$main_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 0
expect_line 'proceed=true'
expect_line 'release_state=draft'
expect_line 'release_id=11'
expect_line 'tag=v0.6.0'
expect_line "sha=$main_sha"
expect_line 'dry_run=false'
pass release-train-draft-resolved

# No matching draft is a successful no-op.
scenario no-draft
write_releases '[]'
current_repo=$main_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 0
expect_line 'proceed=false'
expect_line 'release=no-draft'
pass release-train-no-draft

# A trigger that is not a successful main run is a no-op.
scenario skipped-trigger
write_releases "$draft_fixture"
current_repo=$main_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=topic TRIGGER_CONCLUSION=success
expect_status 0
expect_line 'proceed=false'
expect_line 'release=skipped-trigger'
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=failure
expect_status 0
expect_line 'release=skipped-trigger'
pass release-train-skipped-trigger

# A dispatch from any ref other than main is refused, read-only.
scenario refused-ref
current_repo=$main_repo
run_resolver EVENT=workflow_dispatch GITHUB_REF=refs/heads/topic \
    DISPATCH_TAG=v0.6.0 DISPATCH_SHA="$main_sha" DISPATCH_RELEASE_ID=11
expect_status 1
expect_line 'release=refused-ref'
no_mutation "a refused ref"
pass release-train-refused-ref

# A draft whose commit is not an ancestor of origin/main is refused.
offmain_repo=$(make_repo offmain)
offmain_a=$(git -C "$offmain_repo" rev-parse HEAD)
printf 'second\n' >>"$offmain_repo/content"
git -C "$offmain_repo" add content
git -C "$offmain_repo" -c commit.gpgsign=false commit -qm 'off main'
offmain_b=$(git -C "$offmain_repo" rev-parse HEAD)
git -C "$offmain_repo" tag v0.6.0 "$offmain_b"
git -C "$offmain_repo" update-ref refs/remotes/origin/main "$offmain_a"
scenario not-on-main
write_releases "[{\"id\":12,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"$offmain_b\"}]"
current_repo=$offmain_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 1
expect_line 'release=not-on-main'
no_mutation "a commit off main"
pass release-train-not-on-main

# A commit whose own VERSION disagrees with the tag is refused.
mismatch_repo=$scratch/mismatch
git init -q "$mismatch_repo"
git -C "$mismatch_repo" config user.name witness
git -C "$mismatch_repo" config user.email witness@example.invalid
printf '0.5.0\n' >"$mismatch_repo/VERSION"
git -C "$mismatch_repo" add VERSION
git -C "$mismatch_repo" -c commit.gpgsign=false commit -qm 'old'
mismatch_sha=$(git -C "$mismatch_repo" rev-parse HEAD)
git -C "$mismatch_repo" tag v0.6.0 "$mismatch_sha"
git -C "$mismatch_repo" update-ref refs/remotes/origin/main "$mismatch_sha"
printf '0.6.0\n' >"$mismatch_repo/VERSION"
scenario tag-version-mismatch
write_releases "[{\"id\":13,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"$mismatch_sha\"}]"
current_repo=$mismatch_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 1
expect_line 'release=tag-version-mismatch'
no_mutation "a version mismatch"
pass release-train-tag-version-mismatch

# --- leg verification ---------------------------------------------------
legs_status=0
legs_out=$(EXPECTED="$main_sha" LINUX="$main_sha" PLATFORMS="$main_sha" \
    RETROARCH="$main_sha" sh "$legs" 2>&1) || legs_status=$?
[ "$legs_status" -eq 0 ] && [ "$legs_out" = 'legs=ok' ] ||
    fail "all legs equal did not print legs=ok: $legs_out"
pass release-train-legs-ok

other_sha=0000000000000000000000000000000000000000
for leg in LINUX PLATFORMS RETROARCH; do
    legs_status=0
    case $leg in
        LINUX)
            legs_out=$(EXPECTED="$main_sha" LINUX="$other_sha" \
                PLATFORMS="$main_sha" RETROARCH="$main_sha" \
                sh "$legs" 2>&1) || legs_status=$? ;;
        PLATFORMS)
            legs_out=$(EXPECTED="$main_sha" LINUX="$main_sha" \
                PLATFORMS="$other_sha" RETROARCH="$main_sha" \
                sh "$legs" 2>&1) || legs_status=$? ;;
        RETROARCH)
            legs_out=$(EXPECTED="$main_sha" LINUX="$main_sha" \
                PLATFORMS="$main_sha" RETROARCH="$other_sha" \
                sh "$legs" 2>&1) || legs_status=$? ;;
    esac
    want=$(printf '%s' "$leg" | tr 'A-Z' 'a-z')
    [ "$legs_status" -eq 1 ] || fail "a mismatched $leg returned $legs_status"
    printf '%s\n' "$legs_out" | grep -qx "legs=$want-sha" ||
        fail "a mismatched $leg did not report legs=$want-sha: $legs_out"
done
pass release-train-legs-mismatch

# The workflow lint accepts the real tree.
lint_status=0
lint_out=$(sh "$lint" "$root" 2>&1) || lint_status=$?
[ "$lint_status" -eq 0 ] ||
    fail "the release workflow lint rejected the real tree: $lint_out"
pass release-train-lint-clean
