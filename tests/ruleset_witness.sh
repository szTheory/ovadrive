#!/bin/sh
# Stub-gh witness for tools/apply-ruleset.sh.
#
# It covers a matching --check, each typed drift reason, a create followed by an
# idempotent update to the same id, the context-never-posted refusal, the
# classic-protection refusal and the --replace-classic migration. The stub
# records every invocation, so the witness also proves --check makes no
# mutating call and no output carries a token or path.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
apply=$root/tools/apply-ruleset.sh
ruleset_check=$root/tools/check-ruleset.sh
policy=$root/.github/rulesets/main.json
scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-ruleset-witness.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

stub=$scratch/gh
cat >"$stub" <<'STUB'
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
case "$method $path" in
    "GET /repos/example.invalid/ovadrive/rulesets")
        cat "$STUB_DIR/rulesets.json" ;;
    "GET /repos/example.invalid/ovadrive/rulesets/"*)
        cat "$STUB_DIR/detail.json" ;;
    "GET /repos/example.invalid/ovadrive/commits/main/check-runs?filter=latest")
        cat "$STUB_DIR/checks.json" ;;
    "GET /repos/example.invalid/ovadrive/branches/main/protection")
        if [ -f "$STUB_DIR/protection-absent" ]; then
            printf 'gh: Not Found (HTTP 404)\n' >&2
            exit 1
        fi
        cat "$STUB_DIR/protection.json" ;;
    "DELETE /repos/example.invalid/ovadrive/branches/main/protection")
        : ;;
    "POST /repos/example.invalid/ovadrive/rulesets")
        printf '%s\n' '{"id":42,"name":"main"}' ;;
    "PUT /repos/example.invalid/ovadrive/rulesets/42")
        printf '%s\n' '{"id":42,"name":"main"}' ;;
    *)
        printf 'stub gh: unexpected request %s %s\n' "$method" "$path" >&2
        exit 2 ;;
esac
STUB
chmod +x "$stub"

export GH=$stub REPO=example.invalid/ovadrive RULESET_FILE=$policy

fail() {
    printf 'ruleset-witness: %s\n' "$1" >&2
    exit 1
}

pass() { printf 'pass %s\n' "$1"; }

scenario() {
    STUB_DIR=$scratch/$1
    rm -rf "$STUB_DIR"
    mkdir -p "$STUB_DIR"
    STUB_LOG=$STUB_DIR/calls
    : >"$STUB_LOG"
    export STUB_DIR STUB_LOG
}

run() {
    run_status=0
    run_output=$(sh "$apply" "$@" 2>&1) || run_status=$?
    case $run_output in
        *ovadrive-ruleset* | *"$policy"* | *ghp_*)
            fail "output leaked a path or token: $run_output" ;;
    esac
}

expect() {
    [ "$run_status" -eq "$1" ] ||
        fail "expected status $1, got $run_status: $run_output"
    case $run_output in
        *"$2"*) ;;
        *) fail "expected output '$2', got: $run_output" ;;
    esac
}

calls() { cat "$STUB_LOG"; }

no_mutation() {
    if calls | grep -Eq -- '-X (POST|PUT|DELETE)'; then
        fail "$1 still wrote"
    fi
}

write_rulesets() { printf '%s\n' "$1" >"$STUB_DIR/rulesets.json"; }
write_checks() { printf '%s\n' "$1" >"$STUB_DIR/checks.json"; }
protection_present() {
    printf '%s\n' '{"required_status_checks":{}}' >"$STUB_DIR/protection.json"
}
protection_absent() { : >"$STUB_DIR/protection-absent"; }

# mutate_detail MODE: copy the tracked policy into the stub's live detail and
# apply one planted drift.
mutate_detail() {
    python3 -I - "$policy" "$STUB_DIR/detail.json" "$1" <<'PY'
import json, sys

with open(sys.argv[1]) as handle:
    policy = json.load(handle)

mode = sys.argv[3]
if mode == "enforcement":
    policy["enforcement"] = "evaluate"
elif mode == "bypass":
    policy["bypass_actors"] = [
        {"actor_id": 1, "actor_type": "User", "bypass_mode": "always"}
    ]
elif mode == "context":
    policy["rules"][2]["parameters"]["required_status_checks"].append(
        {"context": "platforms"}
    )
elif mode == "strict":
    policy["rules"][2]["parameters"]["strict_required_status_checks_policy"] = False
elif mode == "name":
    policy["name"] = "other"
elif mode == "target":
    policy["target"] = "tag"
elif mode == "ref-name":
    policy["conditions"]["ref_name"]["include"] = [
        "refs/heads/main",
        "refs/heads/dev",
    ]
elif mode == "deletion":
    policy["rules"] = [r for r in policy["rules"] if r["type"] != "deletion"]
elif mode == "non-fast-forward":
    policy["rules"] = [
        r for r in policy["rules"] if r["type"] != "non_fast_forward"
    ]
elif mode == "merge-methods":
    for rule in policy["rules"]:
        if rule["type"] == "pull_request":
            rule["parameters"]["allowed_merge_methods"] = ["squash"]

with open(sys.argv[2], "w") as handle:
    json.dump(policy, handle)
PY
}

# A matching live ruleset with the context posted is ok and writes nothing.
scenario check-ok
write_rulesets '[{"id":42,"name":"main"}]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
run --check
expect 0 'ruleset=ok'
no_mutation "--check"

# Each planted drift reports its own typed reason and still writes nothing.
for mode in name target enforcement bypass ref-name context strict deletion \
    non-fast-forward merge-methods; do
    scenario "drift-$mode"
    write_rulesets '[{"id":42,"name":"main"}]'
    mutate_detail "$mode"
    write_checks '{"check_runs":[{"name":"required"}]}'
    protection_absent
    run --check
    expect 1 "ruleset=drift reason=$mode"
    no_mutation "--check"
done

scenario drift-missing-ruleset
write_rulesets '[]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
run --check
expect 1 'ruleset=drift reason=missing-ruleset'
no_mutation "--check"

scenario drift-context-not-posted
write_rulesets '[{"id":42,"name":"main"}]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[]}'
protection_absent
run --check
expect 1 'ruleset=drift reason=context-not-posted'
no_mutation "--check"
pass ruleset-witness-drift

# Both mode flags together are a usage error and make no call at all.
scenario both-flags
write_rulesets '[{"id":42,"name":"main"}]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
run --check --apply
expect 2 'usage:'
[ ! -s "$STUB_LOG" ] || fail "both flags still called gh"
pass ruleset-witness-both-flags

# A weakened tracked policy is refused offline before any GitHub call.
scenario policy-refused
write_rulesets '[{"id":42,"name":"main"}]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
bad_policy=$scratch/weakened-policy.json
python3 -I - "$policy" "$bad_policy" <<'PY'
import json, sys
with open(sys.argv[1]) as handle:
    policy = json.load(handle)
policy["bypass_actors"] = [
    {"actor_id": 1, "actor_type": "User", "bypass_mode": "always"}
]
with open(sys.argv[2], "w") as handle:
    json.dump(policy, handle)
PY
run_status=0
run_output=$(RULESET_FILE=$bad_policy sh "$apply" --check 2>&1) || run_status=$?
[ "$run_status" -eq 1 ] ||
    fail "a weakened policy returned $run_status, want 1: $run_output"
case $run_output in
    *'ruleset=error reason=policy'*) ;;
    *) fail "a weakened policy was not refused as policy: $run_output" ;;
esac
case $run_output in
    *"$bad_policy"*) fail "the policy refusal leaked a path: $run_output" ;;
esac
[ ! -s "$STUB_LOG" ] || fail "a weakened policy reached gh"
pass ruleset-witness-policy-refused

# The offline validator itself: one planted policy defect per rule must name the
# rule that fired, so a regressed check-ruleset.sh cannot pass unnoticed.
mutate_policy() {
    python3 -I - "$policy" "$1" "$2" <<'PY'
import json, sys

with open(sys.argv[1]) as handle:
    policy = json.load(handle)

mode = sys.argv[3]
if mode == "top-level":
    policy["extra"] = True
elif mode == "bypass":
    policy["bypass_actors"] = [
        {"actor_id": 1, "actor_type": "User", "bypass_mode": "always"}
    ]
elif mode == "context":
    policy["rules"][2]["parameters"]["required_status_checks"].append(
        {"context": "platforms"}
    )
elif mode == "strict":
    policy["rules"][2]["parameters"]["strict_required_status_checks_policy"] = False
elif mode == "merge-methods":
    for rule in policy["rules"]:
        if rule["type"] == "pull_request":
            rule["parameters"]["allowed_merge_methods"] = ["squash"]
elif mode == "deletion":
    policy["rules"] = [r for r in policy["rules"] if r["type"] != "deletion"]
elif mode == "non-fast-forward":
    policy["rules"] = [
        r for r in policy["rules"] if r["type"] != "non_fast_forward"
    ]
else:
    raise SystemExit("unknown mutation: " + mode)

with open(sys.argv[2], "w") as handle:
    json.dump(policy, handle)
PY
}
for mode in top-level bypass context strict merge-methods deletion \
    non-fast-forward; do
    bad=$scratch/policy-$mode.json
    mutate_policy "$bad" "$mode"
    policy_status=0
    policy_out=$(sh "$ruleset_check" "$bad" 2>&1) || policy_status=$?
    [ "$policy_status" -eq 1 ] ||
        fail "check-ruleset returned $policy_status for $mode, want 1"
    printf '%s\n' "$policy_out" | grep -qx "ruleset-rule=$mode" ||
        fail "check-ruleset did not report ruleset-rule=$mode: $policy_out"
done
pass ruleset-policy-controls

# First apply creates exactly one ruleset.
scenario create
write_rulesets '[]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
run --apply
expect 0 'ruleset=applied'
[ "$(calls | grep -c -- '-X POST /repos/example.invalid/ovadrive/rulesets')" -eq 1 ] ||
    fail "create did not issue exactly one POST"
if calls | grep -q -- '-X PUT'; then
    fail "create issued a PUT"
fi
pass ruleset-witness-create

# A second apply updates the same id and creates no duplicate.
scenario idempotent
write_rulesets '[{"id":42,"name":"main"}]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_absent
run --apply
expect 0 'ruleset=applied'
[ "$(calls | grep -c -- '-X PUT /repos/example.invalid/ovadrive/rulesets/42')" -eq 1 ] ||
    fail "second apply did not issue exactly one PUT to the same id"
if calls | grep -q -- '-X POST'; then
    fail "second apply created a duplicate"
fi
pass ruleset-witness-idempotent

# A context that never posted is refused before any write.
scenario context-refused
write_rulesets '[]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[]}'
protection_absent
run --apply
expect 1 'ruleset=refused reason=context-never-posted'
no_mutation "--apply"
pass ruleset-witness-context-refused

# Classic protection is refused without the flag and deleted with it.
scenario classic-refused
write_rulesets '[]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_present
run --apply
expect 1 'ruleset=refused reason=classic-protection-present'
no_mutation "--apply"

scenario classic-migrated
write_rulesets '[]'
cp "$policy" "$STUB_DIR/detail.json"
write_checks '{"check_runs":[{"name":"required"}]}'
protection_present
run --apply --replace-classic
expect 0 'ruleset=applied'
[ "$(calls | grep -c -- '-X DELETE /repos/example.invalid/ovadrive/branches/main/protection')" -eq 1 ] ||
    fail "migration did not delete classic protection exactly once"
[ "$(calls | grep -c -- '-X POST /repos/example.invalid/ovadrive/rulesets')" -eq 1 ] ||
    fail "migration did not create the ruleset"
post_line=$(calls | grep -n -- '-X POST /repos/example.invalid/ovadrive/rulesets' |
    cut -d: -f1)
delete_line=$(calls | grep -n -- '-X DELETE /repos/example.invalid/ovadrive/branches/main/protection' |
    cut -d: -f1)
[ -n "$post_line" ] && [ -n "$delete_line" ] && [ "$post_line" -lt "$delete_line" ] ||
    fail "classic protection was deleted before the ruleset was written"
pass ruleset-witness-classic-refused
