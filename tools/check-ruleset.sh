#!/bin/sh
# Validate the tracked branch ruleset without GitHub access.
#
# Usage: check-ruleset.sh [FILE]
#
# FILE defaults to .github/rulesets/main.json. On the first violation this
# prints one stable ruleset-rule=<name> token to stderr and exits 1. The rules
# are separate so a planted control names the rule that fired.
set -eu

file=${1:-.github/rulesets/main.json}
if [ ! -f "$file" ]; then
    printf 'ruleset-rule=missing-file\n' >&2
    exit 1
fi

python3 -I - "$file" <<'PY'
import json
import sys


def fail(rule):
    sys.stderr.write("ruleset-rule=%s\n" % rule)
    sys.exit(1)


try:
    with open(sys.argv[1]) as handle:
        policy = json.load(handle)
except (OSError, ValueError):
    fail("json")

if not isinstance(policy, dict):
    fail("json")

if set(policy) != {
    "name",
    "target",
    "enforcement",
    "bypass_actors",
    "conditions",
    "rules",
}:
    fail("top-level")

if policy.get("name") != "main":
    fail("name")
if policy.get("target") != "branch":
    fail("target")
if policy.get("enforcement") != "active":
    fail("enforcement")
if policy.get("bypass_actors") != []:
    fail("bypass")

conditions = policy.get("conditions")
if not isinstance(conditions, dict):
    fail("ref-include")
ref = conditions.get("ref_name")
if not isinstance(ref, dict):
    fail("ref-include")
if ref.get("include") != ["refs/heads/main"]:
    fail("ref-include")
if ref.get("exclude") != []:
    fail("ref-exclude")

rules = policy.get("rules")
if not isinstance(rules, list):
    fail("rules")
by_type = {}
for rule in rules:
    if not isinstance(rule, dict) or "type" not in rule:
        fail("rules")
    by_type[rule["type"]] = rule

if "deletion" not in by_type:
    fail("deletion")
if "non_fast_forward" not in by_type:
    fail("non-fast-forward")

checks_rule = by_type.get("required_status_checks")
if not isinstance(checks_rule, dict):
    fail("context")
params = checks_rule.get("parameters")
if not isinstance(params, dict):
    fail("context")
checks = params.get("required_status_checks")
if not isinstance(checks, list) or len(checks) != 1:
    fail("context")
if not isinstance(checks[0], dict) or checks[0].get("context") != "required":
    fail("context")
if params.get("strict_required_status_checks_policy") is not True:
    fail("strict")

pull = by_type.get("pull_request")
if not isinstance(pull, dict):
    fail("merge-methods")
pull_params = pull.get("parameters")
if not isinstance(pull_params, dict):
    fail("merge-methods")
if pull_params.get("allowed_merge_methods") != ["merge"]:
    fail("merge-methods")
PY
