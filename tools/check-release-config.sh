#!/bin/sh
# Validate the release-please configuration offline. Every rule prints a stable
# "release-config-rule=<name>" to stderr and exits 1, so a planted control names
# the rule that fired. An optional ROOT argument lets the witness run the same
# rules against a scratch tree; the expected bootstrap SHA is always resolved
# from the validator's own repository, so a scratch tree needs no tag.
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
repo_root=$(CDPATH= cd -- "$script_dir/.." && pwd)
root=${1:-$repo_root}

rule() {
    printf 'release-config-rule=%s\n' "$1" >&2
    exit 1
}

config=$root/release-please-config.json
manifest=$root/.release-please-manifest.json
workflow=$root/.github/workflows/release-please.yml

[ -f "$config" ] || rule json
[ -f "$manifest" ] || rule manifest
[ -f "$workflow" ] || rule workflow-trigger

expected_sha=$(git -C "$repo_root" rev-parse 'v0.5.1^{commit}' 2>/dev/null) ||
    rule bootstrap-sha

# The JSON rules run in one isolated interpreter. It prints the rule name and
# exits 1 on the first violation; an empty or unparseable result is a JSON
# failure so a crash cannot pass silently.
config_rule=$(python3 -I - "$config" "$manifest" "$expected_sha" <<'PY'
import json
import sys

config_path, manifest_path, expected_sha = sys.argv[1], sys.argv[2], sys.argv[3]


def fail(name):
    print(name)
    sys.exit(1)


try:
    with open(config_path, encoding="utf-8") as handle:
        config = json.load(handle)
except Exception:
    fail("json")

packages = config.get("packages")
if not isinstance(packages, dict) or list(packages) != ["."]:
    fail("packages")
package = packages["."]

if package.get("release-type") != "simple":
    fail("release-type")
if package.get("version-file") != "VERSION":
    fail("version-file")
if package.get("include-v-in-tag") is not True:
    fail("include-v-in-tag")
if package.get("draft") is not True:
    fail("draft")
if package.get("force-tag-creation") is not True:
    fail("force-tag-creation")

sha = config.get("bootstrap-sha")
if (
    not isinstance(sha, str)
    or len(sha) != 40
    or any(char not in "0123456789abcdef" for char in sha)
    or sha != expected_sha
):
    fail("bootstrap-sha")


def walk(node):
    if isinstance(node, dict):
        for key, value in node.items():
            if key == "extra-files":
                fail("extra-files")
            walk(value)
    elif isinstance(node, list):
        for item in node:
            walk(item)


walk(config)

try:
    with open(manifest_path, encoding="utf-8") as handle:
        manifest = json.load(handle)
except Exception:
    fail("manifest")
if manifest != {".": "0.5.0"}:
    fail("manifest")

sys.exit(0)
PY
) || rule "${config_rule:-json}"

grep -Eq '^  push:$' "$workflow" || rule workflow-trigger
grep -Eq '^    branches: \[main\]$' "$workflow" || rule workflow-trigger
[ "$(awk '/^jobs:$/ { jobs = 1; next }
          jobs && /^  [a-z][a-z0-9-]*:$/ { count++ }
          END { print count + 0 }' "$workflow")" -eq 1 ] ||
    rule workflow-jobs
grep -Eq '^  contents: write$' "$workflow" || rule workflow-permissions
grep -Eq '^  pull-requests: write$' "$workflow" || rule workflow-permissions
grep -Eq 'uses: googleapis/release-please-action@[0-9a-f]{40}([[:space:]]|$)' \
    "$workflow" || rule workflow-pin
grep -Eq '^    timeout-minutes: 10$' "$workflow" || rule workflow-timeout

exit 0
