#!/bin/sh
# Apply the tracked branch ruleset to GitHub, or compare it read-only.
#
# Usage: apply-ruleset.sh --check | --apply [--replace-classic]
#
# --check is read-only: it compares the live ruleset and the posted context to
# the tracked file and prints ruleset=ok or ruleset=drift reason=<typed>.
# --apply is idempotent: it creates the ruleset when absent and updates the
# same id when present. It refuses a context that never posted. It refuses to
# touch classic protection unless --replace-classic is passed, and then deletes
# classic protection before applying.
#
# REPO (owner/name) comes from the environment or gh repo view. GH names the
# command (default gh) so a witness can substitute a stub, and RULESET_FILE
# names the tracked policy. No token or path is printed.
set -eu

usage() {
    printf '%s\n' \
        'usage: apply-ruleset.sh --check | --apply [--replace-classic]' >&2
    exit 2
}

mode=
replace_classic=0
for arg in "$@"; do
    case $arg in
        --check) mode=check ;;
        --apply) mode=apply ;;
        --replace-classic) replace_classic=1 ;;
        *) usage ;;
    esac
done
[ -n "$mode" ] || usage

gh=${GH:-gh}
file=${RULESET_FILE:-.github/rulesets/main.json}
if [ ! -f "$file" ]; then
    printf 'ruleset=error reason=missing-file\n' >&2
    exit 1
fi

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-ruleset.XXXXXX")
cleanup() { rm -rf "$scratch"; }
trap cleanup EXIT HUP INT TERM

if [ -z "${REPO:-}" ]; then
    REPO=$("$gh" repo view --json nameWithOwner -q .nameWithOwner)
fi

# ruleset_id: the id of the ruleset named main, or empty when absent.
ruleset_id() {
    "$gh" api "/repos/$REPO/rulesets" >"$scratch/rulesets.json" || return 1
    python3 -I - "$scratch/rulesets.json" main <<'PY' || return 1
import json, sys
try:
    with open(sys.argv[1]) as handle:
        rulesets = json.load(handle)
except (OSError, ValueError):
    sys.exit(2)
for entry in rulesets:
    if isinstance(entry, dict) and entry.get("name") == sys.argv[2]:
        print(entry.get("id", ""))
        break
PY
}

# context_posted: 0 when the required context has a check run on main.
context_posted() {
    "$gh" api "/repos/$REPO/commits/main/check-runs?filter=latest" \
        >"$scratch/checks.json" || return 1
    python3 -I - "$scratch/checks.json" <<'PY'
import json, sys
try:
    with open(sys.argv[1]) as handle:
        data = json.load(handle)
except (OSError, ValueError):
    sys.exit(2)
for run in data.get("check_runs", []):
    if isinstance(run, dict) and run.get("name") == "required":
        sys.exit(0)
sys.exit(1)
PY
}

# compare_policy WANT LIVE: print the first typed drift reason, or nothing.
compare_policy() {
    python3 -I - "$1" "$2" <<'PY'
import json, sys


def load(path):
    with open(path) as handle:
        return json.load(handle)


def fail(rule):
    sys.stdout.write(rule + "\n")
    sys.exit(1)


def rules_of(policy):
    return {
        rule.get("type"): rule
        for rule in policy.get("rules", [])
        if isinstance(rule, dict)
    }


def parameters(rule):
    return (rule or {}).get("parameters") or {}


try:
    want = load(sys.argv[1])
    live = load(sys.argv[2])
except (OSError, ValueError):
    fail("missing-ruleset")

want_rules = rules_of(want)
live_rules = rules_of(live)

if live.get("enforcement") != want.get("enforcement"):
    fail("enforcement")
if live.get("bypass_actors") != want.get("bypass_actors"):
    fail("bypass")

want_checks = parameters(want_rules.get("required_status_checks")).get(
    "required_status_checks", []
)
live_checks = parameters(live_rules.get("required_status_checks")).get(
    "required_status_checks", []
)
if live_checks != want_checks:
    fail("context")

if "deletion" in want_rules and "deletion" not in live_rules:
    fail("deletion")
if "non_fast_forward" in want_rules and "non_fast_forward" not in live_rules:
    fail("non-fast-forward")

want_methods = parameters(want_rules.get("pull_request")).get(
    "allowed_merge_methods", []
)
live_methods = parameters(live_rules.get("pull_request")).get(
    "allowed_merge_methods", []
)
if live_methods != want_methods:
    fail("merge-methods")
sys.exit(0)
PY
}

if [ "$mode" = check ]; then
    if ! id=$(ruleset_id); then
        printf 'ruleset=error reason=ruleset-list\n' >&2
        exit 1
    fi
    if [ -z "$id" ]; then
        printf 'ruleset=drift reason=missing-ruleset\n'
        exit 1
    fi
    if ! "$gh" api "/repos/$REPO/rulesets/$id" >"$scratch/detail.json"; then
        printf 'ruleset=drift reason=missing-ruleset\n'
        exit 1
    fi
    if ! reason=$(compare_policy "$file" "$scratch/detail.json"); then
        printf 'ruleset=drift reason=%s\n' "$reason"
        exit 1
    fi
    if ! context_posted; then
        printf 'ruleset=drift reason=context-not-posted\n'
        exit 1
    fi
    printf 'ruleset=ok\n'
    exit 0
fi

if ! context_posted; then
    printf 'ruleset=refused reason=context-never-posted\n'
    exit 1
fi

protection_status=0
"$gh" api "/repos/$REPO/branches/main/protection" \
    >"$scratch/protection.json" 2>"$scratch/protection.err" ||
    protection_status=$?
if [ "$protection_status" -ne 0 ]; then
    if ! grep -q '404' "$scratch/protection.err"; then
        printf 'ruleset=error reason=protection-read\n' >&2
        exit 1
    fi
elif [ "$replace_classic" -ne 1 ]; then
    printf 'ruleset=refused reason=classic-protection-present\n'
    exit 1
else
    "$gh" api -X DELETE "/repos/$REPO/branches/main/protection" >/dev/null
fi

if ! id=$(ruleset_id); then
    printf 'ruleset=error reason=ruleset-list\n' >&2
    exit 1
fi
if [ -z "$id" ]; then
    "$gh" api -X POST "/repos/$REPO/rulesets" --input "$file" >/dev/null
else
    "$gh" api -X PUT "/repos/$REPO/rulesets/$id" --input "$file" >/dev/null
fi
printf 'ruleset=applied\n'
