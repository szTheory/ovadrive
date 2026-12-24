#!/bin/sh
# Apply or compare the tracked `release` environment policy.
#
# Usage: apply-release-environment.sh --check | --apply
#
# The policy is the tracked `.github/environments/release.json`: a custom
# branch policy restricted to `main`, no protected-branch allowance, and no
# required reviewers. --check is read-only and prints release-environment=ok or
# release-environment=drift reason=<typed>. --apply validates the tracked policy
# offline, creates or updates the environment, reconciles the branch policies to
# exactly `main`, and re-runs the check. Both modes refuse to run together, and
# no token or path is printed. GH (default gh), REPO and ENVIRONMENT_FILE
# override the defaults so a witness can substitute a stub.
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

usage() {
    printf 'usage: apply-release-environment.sh --check | --apply\n' >&2
    exit 2
}

check_seen=0
apply_seen=0
for arg in "$@"; do
    case $arg in
        --check) check_seen=1 ;;
        --apply) apply_seen=1 ;;
        *) usage ;;
    esac
done
if [ "$check_seen" -eq 1 ] && [ "$apply_seen" -eq 1 ]; then
    usage
fi
mode=
if [ "$check_seen" -eq 1 ]; then
    mode=check
fi
if [ "$apply_seen" -eq 1 ]; then
    mode=apply
fi
[ -n "$mode" ] || usage

gh=${GH:-gh}
file=${ENVIRONMENT_FILE:-.github/environments/release.json}
if [ ! -f "$file" ]; then
    printf 'release-environment=error reason=missing-file\n' >&2
    exit 1
fi

# Validate the tracked policy offline before any GitHub call, so a weakened or
# malformed file cannot be applied from a local --apply.
if ! python3 -I - "$file" <<'PY'
import json
import sys

try:
    with open(sys.argv[1]) as handle:
        policy = json.load(handle)
except (OSError, ValueError):
    sys.exit(1)
if not isinstance(policy, dict):
    sys.exit(1)
if policy.get("name") != "release":
    sys.exit(1)
policy_branch = policy.get("deployment_branch_policy") or {}
if policy_branch.get("protected_branches") is not False:
    sys.exit(1)
if policy_branch.get("custom_branch_policies") is not True:
    sys.exit(1)
branches = policy.get("branch_policies")
if not isinstance(branches, list) or len(branches) != 1:
    sys.exit(1)
if branches[0].get("name") != "main" or branches[0].get("type") != "branch":
    sys.exit(1)
if policy.get("reviewers") != []:
    sys.exit(1)
PY
then
    printf 'release-environment=error reason=policy\n' >&2
    exit 1
fi

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-release-environment.XXXXXX")
cleanup() { rm -rf "$scratch"; }
trap cleanup EXIT HUP INT TERM

if [ -z "${REPO:-}" ]; then
    REPO=$("$gh" repo view --json nameWithOwner -q .nameWithOwner)
fi

# compare ENV_JSON BRANCH_JSON: print the first typed drift reason, or nothing.
compare() {
    python3 -I - "$1" "$2" <<'PY'
import json
import sys


def load(path):
    with open(path) as handle:
        return json.load(handle)


try:
    environment = load(sys.argv[1])
    branches = load(sys.argv[2])
except (OSError, ValueError):
    print("environment-read")
    sys.exit(0)

policy = environment.get("deployment_branch_policy") or {}
if policy.get("custom_branch_policies") is not True:
    print("deployment-branch-policy")
    sys.exit(0)
for rule in environment.get("protection_rules") or []:
    if isinstance(rule, dict) and rule.get("type") == "required_reviewers":
        print("reviewers")
        sys.exit(0)
names = [
    entry.get("name")
    for entry in (branches.get("branch_policies") or [])
    if isinstance(entry, dict)
]
if names != ["main"]:
    print("branch-policy")
    sys.exit(0)
PY
}

# check_env: read the live environment and branch policies, print ok or drift.
check_env() {
    if ! "$gh" api "repos/$REPO/environments/release" \
        >"$scratch/env.json" 2>/dev/null; then
        printf 'release-environment=drift reason=missing-environment\n'
        exit 1
    fi
    if ! "$gh" api "repos/$REPO/environments/release/deployment-branch-policies" \
        >"$scratch/branch.json" 2>/dev/null; then
        printf 'release-environment=drift reason=branch-policy\n'
        exit 1
    fi
    reason=$(compare "$scratch/env.json" "$scratch/branch.json")
    if [ -n "$reason" ]; then
        printf 'release-environment=drift reason=%s\n' "$reason"
        exit 1
    fi
    printf 'release-environment=ok\n'
}

if [ "$mode" = check ]; then
    check_env
    exit 0
fi

# --apply: the environment body is the tracked policy minus the branch list,
# which is a separate API resource.
python3 -I - "$file" >"$scratch/body.json" <<'PY'
import json
import sys

with open(sys.argv[1]) as handle:
    policy = json.load(handle)
body = {"deployment_branch_policy": policy["deployment_branch_policy"]}
if policy.get("reviewers"):
    body["reviewers"] = policy["reviewers"]
print(json.dumps(body))
PY
if ! "$gh" api -X PUT "repos/$REPO/environments/release" \
    --input "$scratch/body.json" >/dev/null; then
    printf 'release-environment=error reason=environment-write\n' >&2
    exit 1
fi

# Reconcile the branch policies to exactly `main`: create it when absent and
# remove any other policy.
if ! "$gh" api "repos/$REPO/environments/release/deployment-branch-policies" \
    >"$scratch/branch.json" 2>/dev/null; then
    : >"$scratch/branch.json"
fi
python3 -I - "$scratch/branch.json" >"$scratch/branch.tsv" <<'PY'
import json
import sys

try:
    with open(sys.argv[1]) as handle:
        data = json.load(handle)
except (OSError, ValueError):
    data = {}
for entry in data.get("branch_policies") or []:
    if isinstance(entry, dict):
        print("%s\t%s" % (entry.get("name", ""), entry.get("id", "")))
PY
have_main=$(awk -F '\t' '$1 == "main" { count++ } END { print count + 0 }' \
    "$scratch/branch.tsv")
if [ "$have_main" -eq 0 ]; then
    printf '{"name":"main","type":"branch"}\n' >"$scratch/branch-post.json"
    if ! "$gh" api -X POST \
        "repos/$REPO/environments/release/deployment-branch-policies" \
        --input "$scratch/branch-post.json" >/dev/null; then
        printf 'release-environment=error reason=branch-write\n' >&2
        exit 1
    fi
fi
awk -F '\t' '$1 != "main" && $2 != "" { print $2 }' "$scratch/branch.tsv" |
    while IFS= read -r id; do
        [ -n "$id" ] || continue
        "$gh" api -X DELETE \
            "repos/$REPO/environments/release/deployment-branch-policies/$id" \
            >/dev/null || :
    done

if ! check_env >"$scratch/check.log" 2>&1; then
    cat "$scratch/check.log" >&2
    printf 'release-environment=error reason=verify\n' >&2
    exit 1
fi
printf 'release-environment=applied\n'
