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

# A commit that a different published release already targets is refused.
released_repo=$(make_repo released)
released_sha=$(git -C "$released_repo" rev-parse HEAD)
git -C "$released_repo" tag v0.6.0 "$released_sha"
git -C "$released_repo" tag v0.5.0 "$released_sha"
git -C "$released_repo" update-ref refs/remotes/origin/main "$released_sha"
scenario commit-already-released
write_releases "[{\"id\":21,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"$released_sha\"},{\"id\":20,\"tag_name\":\"v0.5.0\",\"draft\":false,\"prerelease\":true,\"target_commitish\":\"$released_sha\"}]"
current_repo=$released_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 1
expect_line 'release=commit-already-released'
no_mutation "an already-released commit"
pass release-train-commit-already-released

# A draft whose tag resolves to a different commit than the draft targets is a
# moved tag and is refused.
moved_repo=$(make_repo moved)
moved_a=$(git -C "$moved_repo" rev-parse HEAD)
printf 'b\n' >>"$moved_repo/content"
git -C "$moved_repo" add content
git -C "$moved_repo" -c commit.gpgsign=false commit -qm 'b'
moved_b=$(git -C "$moved_repo" rev-parse HEAD)
git -C "$moved_repo" tag v0.6.0 "$moved_a"
git -C "$moved_repo" update-ref refs/remotes/origin/main "$moved_b"
scenario tag-moved
write_releases "[{\"id\":22,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"$moved_b\"}]"
current_repo=$moved_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 1
expect_line 'release=tag-moved'
no_mutation "a moved tag"
pass release-train-tag-moved

# A draft whose tag is absent is refused.
notag_repo=$(make_repo notag)
notag_sha=$(git -C "$notag_repo" rev-parse HEAD)
git -C "$notag_repo" update-ref refs/remotes/origin/main "$notag_sha"
scenario no-tag
write_releases "[{\"id\":23,\"tag_name\":\"v0.6.0\",\"draft\":true,\"target_commitish\":\"main\"}]"
current_repo=$notag_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 1
expect_line 'release=no-tag'
no_mutation "an absent tag"
pass release-train-no-tag

# A published latest tag is an unchanged no-op that writes nothing.
scenario published-latest
write_releases "[{\"id\":24,\"tag_name\":\"v0.6.0\",\"draft\":false,\"prerelease\":false,\"target_commitish\":\"$main_sha\"}]"
current_repo=$main_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 0
expect_line 'proceed=false'
expect_line 'release=unchanged'
no_mutation "a published latest re-run"
pass release-train-published-latest

# A published prerelease re-run resolves and proceeds without a write.
scenario published-prerelease
write_releases "[{\"id\":25,\"tag_name\":\"v0.6.0\",\"draft\":false,\"prerelease\":true,\"target_commitish\":\"$main_sha\"}]"
current_repo=$main_repo
run_resolver EVENT=workflow_run TRIGGER_BRANCH=main TRIGGER_CONCLUSION=success
expect_status 0
expect_line 'proceed=true'
expect_line 'release_state=published-prerelease'
expect_line 'release_id=25'
no_mutation "a published prerelease re-run"
pass release-train-published-prerelease

# A dispatch that addresses a published release is refused.
scenario dispatch-published
write_releases "[{\"id\":26,\"tag_name\":\"v0.6.0\",\"draft\":false,\"prerelease\":true}]"
write_release '{"draft":false}'
current_repo=$main_repo
run_resolver EVENT=workflow_dispatch GITHUB_REF=refs/heads/main \
    DISPATCH_TAG=v0.6.0 DISPATCH_SHA="$main_sha" DISPATCH_RELEASE_ID=26
expect_status 1
expect_line 'release=already-published'
no_mutation "a dispatch against a published release"
pass release-train-dispatch-published

# A dispatch release id that is not a plain number is refused before any read:
# a line break in it would otherwise add a second sha= line to the block.
for bad_id in "$(printf '26#\nsha=%040d' 0)" '26/assets' 'latest'; do
    scenario bad-release-id
    current_repo=$main_repo
    run_resolver EVENT=workflow_dispatch GITHUB_REF=refs/heads/main \
        DISPATCH_TAG=v0.6.0 DISPATCH_SHA="$main_sha" \
        DISPATCH_RELEASE_ID="$bad_id"
    expect_status 1
    expect_line 'release=bad-release-id'
    [ ! -s "$stub_log" ] || fail "a bad release id reached gh"
done
pass release-train-bad-release-id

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

# --- workflow lint planted controls -------------------------------------
# Each wave-1 rule is proven live: a scratch copy plants one defect and the
# lint must report exactly that rule. A rule that silently stopped firing would
# leave the control failing.
make_lint_tree() {
    lint_tree=$scratch/lint-$1
    rm -rf "$lint_tree"
    mkdir -p "$lint_tree/.github/workflows"
    cp "$root/.github/workflows/release.yml" \
        "$lint_tree/.github/workflows/release.yml"
    cp "$root/.github/workflows/platforms.yml" \
        "$lint_tree/.github/workflows/platforms.yml"
    cp "$root/.github/workflows/retroarch.yml" \
        "$lint_tree/.github/workflows/retroarch.yml"
    printf '%s' "$lint_tree"
}

mutate_platforms() {
    python3 -I - "$root/.github/workflows/platforms.yml" \
        "$1/.github/workflows/platforms.yml" "$2" <<'PY'
import sys

src, dst, mode = sys.argv[1], sys.argv[2], sys.argv[3]
with open(src) as handle:
    text = handle.read()


def sub(old, new):
    global text
    if old not in text:
        raise SystemExit("missing: " + old)
    text = text.replace(old, new, 1)


if mode == "sha-assertion-shell":
    sub("        id: assert\n        shell: bash\n", "        id: assert\n")
else:
    raise SystemExit("unknown mutation: " + mode)

with open(dst, "w") as handle:
    handle.write(text)
PY
}

mutate_release() {
    python3 -I - "$root/.github/workflows/release.yml" \
        "$1/.github/workflows/release.yml" "$2" <<'PY'
import sys

source, destination, mode = sys.argv[1], sys.argv[2], sys.argv[3]
with open(source) as handle:
    text = handle.read()


def sub(old, new):
    global text
    if old not in text:
        raise SystemExit("missing: " + old)
    text = text.replace(old, new, 1)


if mode == "trigger-workflow-run":
    sub('    workflows: ["Release please"]\n', '    workflows: ["Other"]\n')
elif mode == "trigger-dispatch":
    sub("        required: true\n        type: string\n", "        type: string\n")
elif mode == "concurrency":
    sub("  cancel-in-progress: false\n", "  cancel-in-progress: true\n")
elif mode == "timeout":
    sub("    timeout-minutes: 10\n", "")
elif mode == "uses-pin":
    sub(
        "actions/checkout@11bd71901bbe5b1630ceea73d27597364c9af683 # v4.2.2",
        "actions/checkout@v4",
    )
elif mode == "ref-argument":
    sub("    with:\n      ref: ${{ needs.resolve.outputs.sha }}\n", "    with:\n")
elif mode == "sha-assertion":
    sub("          actual=$(git rev-parse HEAD)\n", "")
elif mode == "permissions":
    sub(
        "permissions:\n  contents: read\n  actions: read\n",
        "permissions:\n  contents: write\n  actions: read\n",
    )
elif mode == "continue-on-error":
    sub(
        "      - run: tools/check.sh\n",
        "      - run: tools/check.sh\n        continue-on-error: true\n",
    )
elif mode == "resolver-proceed":
    sub(
        "    needs: resolve\n    if: needs.resolve.outputs.proceed == 'true'\n"
        "    runs-on: ubuntu-latest\n    timeout-minutes: 15\n",
        "    needs: resolve\n    runs-on: ubuntu-latest\n    timeout-minutes: 15\n",
    )
elif mode == "resolve-origin":
    sub("    if: >-\n      github.event_name == 'workflow_dispatch' ||\n"
        "      (github.event.workflow_run.event == 'push' &&\n"
        "      github.event.workflow_run.head_repository.full_name == github.repository)\n", "")
elif mode == "resolve-origin-repository":
    sub("github.event.workflow_run.head_repository.full_name == github.repository",
        "github.event.workflow_run.head_branch == 'main'")
elif mode == "resolve-origin-event":
    sub("github.event.workflow_run.event == 'push' &&",
        "github.event.workflow_run.event != '' &&")
else:
    raise SystemExit("unknown mutation: " + mode)

with open(destination, "w") as handle:
    handle.write(text)
PY
}

expect_release_rule() {
    expect_tree=$1
    expect_rule_name=$2
    lint_status=0
    lint_out=$(sh "$lint" "$expect_tree" 2>&1) || lint_status=$?
    [ "$lint_status" -eq 1 ] ||
        fail "the lint returned $lint_status for $expect_rule_name, want 1"
    printf '%s\n' "$lint_out" | grep -qx "release-workflow=$expect_rule_name" ||
        fail "the lint did not report release-workflow=$expect_rule_name: $lint_out"
}

for rule in trigger-workflow-run trigger-dispatch concurrency timeout uses-pin \
    ref-argument sha-assertion permissions continue-on-error resolver-proceed; do
    tree=$(make_lint_tree "$rule")
    mutate_release "$tree" "$rule"
    expect_release_rule "$tree" "$rule"
    pass "release-train-lint-$rule"
done

# --- Only this repository's own push may start the resolver ---
# `branches: [main]` matches a fork's branch name too, and resolve runs the
# checked-out script with a write token.
for mode in resolve-origin resolve-origin-repository resolve-origin-event; do
    tree=$(make_lint_tree "$mode")
    mutate_release "$tree" "$mode"
    expect_release_rule "$tree" resolve-origin
    pass "release-train-lint-$mode"
done

# --- The Windows-capable SHA assertion must declare bash on its own step ---
lint_tree=$(make_lint_tree sha-assertion-shell)
mutate_platforms "$lint_tree" sha-assertion-shell
expect_release_rule "$lint_tree" sha-assertion-shell
pass "release-train-lint-sha-assertion-shell"

# --- release environment apply/check ------------------------------------
env_stub=$scratch/env-gh
cat >"$env_stub" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >>"$STUB_LOG"
case $1 in
    api) shift ;;
    *) printf 'stub gh: unexpected command\n' >&2; exit 2 ;;
esac
method=GET
if [ "${1:-}" = -X ]; then
    method=$2
    shift 2
fi
path=${1:-}
shift || true
while [ $# -gt 0 ]; do
    case $1 in
        --input) shift 2 ;;
        *) shift ;;
    esac
done
case "$method $path" in
    "GET "*"/environments/release")
        if [ -f "$STUB_DIR/env-missing" ]; then
            printf 'gh: Not Found (HTTP 404)\n' >&2
            exit 1
        fi
        cat "$STUB_DIR/env.json" ;;
    "GET "*"/deployment-branch-policies")
        if [ -f "$STUB_DIR/bp-after.json" ]; then
            cat "$STUB_DIR/bp-after.json"
        else
            cat "$STUB_DIR/bp.json"
        fi ;;
    "PUT "*"/environments/release") : ;;
    "POST "*"/deployment-branch-policies")
        printf '%s\n' '{"branch_policies":[{"name":"main","id":1}]}' \
            >"$STUB_DIR/bp-after.json" ;;
    "DELETE "*"/deployment-branch-policies/"*)
        printf '%s\n' '{"branch_policies":[{"name":"main","id":1}]}' \
            >"$STUB_DIR/bp-after.json" ;;
    *)
        printf 'stub gh: unexpected %s %s\n' "$method" "$path" >&2
        exit 2 ;;
esac
STUB
chmod +x "$env_stub"

env_apply=$root/tools/apply-release-environment.sh

env_scenario() {
    env_dir=$scratch/env-$1
    rm -rf "$env_dir"
    mkdir -p "$env_dir"
    env_log=$env_dir/calls
    : >"$env_log"
}
write_env() { printf '%s\n' "$1" >"$env_dir/env.json"; }
write_bp() { printf '%s\n' "$1" >"$env_dir/bp.json"; }

run_env() {
    env_status=0
    env_out=$(env GH="$env_stub" REPO=example.invalid/ovadrive \
        STUB_DIR="$env_dir" STUB_LOG="$env_log" sh "$env_apply" "$@" 2>&1) ||
        env_status=$?
}

env_expect_status() {
    [ "$env_status" -eq "$1" ] ||
        fail "expected environment status $1, got $env_status: $env_out"
}

env_expect() {
    case $env_out in
        *"$1"*) ;;
        *) fail "expected environment output '$1', got: $env_out" ;;
    esac
}

env_no_mutation() {
    if grep -Eq -- '-X (POST|PUT|DELETE)' "$env_log"; then
        fail "$1 wrote to the environment"
    fi
}

env_matching='{"name":"release","deployment_branch_policy":{"protected_branches":false,"custom_branch_policies":true},"protection_rules":[]}'
env_bp_main='{"branch_policies":[{"name":"main","id":1}]}'

# A matching live environment is ok and writes nothing.
env_scenario check-ok
write_env "$env_matching"
write_bp "$env_bp_main"
run_env --check
env_expect_status 0
env_expect 'release-environment=ok'
env_no_mutation "--check"
pass release-environment-check-ok

# A missing environment is typed drift.
env_scenario missing
write_env "$env_matching"
write_bp "$env_bp_main"
: >"$env_dir/env-missing"
run_env --check
env_expect_status 1
env_expect 'release-environment=drift reason=missing-environment'
env_no_mutation "--check"
pass release-environment-missing

# A branch policy that is not exactly main is typed drift.
env_scenario branch-drift
write_env "$env_matching"
write_bp '{"branch_policies":[{"name":"dev","id":2}]}'
run_env --check
env_expect_status 1
env_expect 'release-environment=drift reason=branch-policy'
env_no_mutation "--check"
pass release-environment-branch-drift

# A required-reviewer protection rule is typed drift.
env_scenario reviewer-drift
write_env '{"name":"release","deployment_branch_policy":{"protected_branches":false,"custom_branch_policies":true},"protection_rules":[{"type":"required_reviewers","reviewers":[]}]}'
write_bp "$env_bp_main"
run_env --check
env_expect_status 1
env_expect 'release-environment=drift reason=reviewers'
env_no_mutation "--check"
pass release-environment-reviewer-drift

# An idempotent apply updates the same environment and creates no branch.
env_scenario idempotent
write_env "$env_matching"
write_bp "$env_bp_main"
run_env --apply
env_expect_status 0
env_expect 'release-environment=applied'
[ "$(grep -c -- '-X PUT .*environments/release' "$env_log")" -eq 1 ] ||
    fail "an idempotent apply did not issue exactly one PUT"
if grep -q -- '-X POST' "$env_log"; then
    fail "an idempotent apply created a duplicate branch policy"
fi
if grep -q -- '-X DELETE' "$env_log"; then
    fail "an idempotent apply deleted a branch policy"
fi
pass release-environment-idempotent

# An apply creates the main branch policy when it is absent.
env_scenario create-main
write_env "$env_matching"
write_bp '{"branch_policies":[]}'
run_env --apply
env_expect_status 0
env_expect 'release-environment=applied'
[ "$(grep -c -- '-X POST .*deployment-branch-policies' "$env_log")" -eq 1 ] ||
    fail "an apply with no main policy did not create exactly one branch policy"
pass release-environment-create-main

