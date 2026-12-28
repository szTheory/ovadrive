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

# The manifest must name the last released version, so it is compared to VERSION
# rather than to a literal seed. The 0.5.0 seed was the bootstrap value that made
# the first release-please version 0.6.0; it is history, not the live invariant.
version=$(sed -n '1p' "$root/VERSION" 2>/dev/null || :)
[ -n "$version" ] || rule manifest

# The JSON rules run in one isolated interpreter. It prints the rule name and
# exits 1 on the first violation; an empty or unparseable result is a JSON
# failure so a crash cannot pass silently.
config_rule=$(python3 -I - "$config" "$manifest" "$expected_sha" "$version" <<'PY'
import json
import sys

config_path, manifest_path, expected_sha, version = (
    sys.argv[1],
    sys.argv[2],
    sys.argv[3],
    sys.argv[4],
)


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


# release-please may rewrite one extra file, the tracked release body, so the
# release pull request carries the new version. Any other entry is refused, and
# so is an "extra-files" key anywhere else: the generated .info template and the
# version define stay out of the updater's reach.
if package.get("extra-files") != ["RELEASE-NOTES.md"]:
    fail("extra-files")


def walk(node):
    if isinstance(node, dict):
        for key, value in node.items():
            if key == "extra-files":
                fail("extra-files")
            walk(value)
    elif isinstance(node, list):
        for item in node:
            walk(item)


allowed = {key: value for key, value in package.items() if key != "extra-files"}
walk(dict(config, packages={".": allowed}))

try:
    with open(manifest_path, encoding="utf-8") as handle:
        manifest = json.load(handle)
except Exception:
    fail("manifest")
if manifest != {".": version}:
    fail("manifest")

sys.exit(0)
PY
) || rule "${config_rule:-json}"

grep -Eq '^  push:$' "$workflow" || rule workflow-trigger
grep -Eq '^    branches: \[main\]$' "$workflow" || rule workflow-trigger
[ "$(awk '/^jobs:$/ { jobs = 1; next }
          jobs && /^  [A-Za-z_][A-Za-z0-9_-]*:$/ { count++ }
          END { print count + 0 }' "$workflow")" -eq 1 ] ||
    rule workflow-jobs
grep -Eq '^  release-please:$' "$workflow" || rule workflow-job-name
grep -Eq '^  contents: write$' "$workflow" || rule workflow-permissions
grep -Eq '^  pull-requests: write$' "$workflow" || rule workflow-permissions
# The release PR must be opened with a credential other than the workflow
# GITHUB_TOKEN, because GitHub suppresses pull_request runs for events it
# creates. The App installation token is preferred, then the PAT; the
# expression's FIRST operand must be one of those, so a github.token-first
# expression (which would silently fall back to the suppressed identity) fails.
grep -Eq '^[[:space:]]+token:[[:space:]]*\$\{\{[[:space:]]*(steps\.app-token\.outputs\.token|secrets\.RELEASE_PLEASE_TOKEN)' \
    "$workflow" || rule workflow-token
grep -Eq 'uses: googleapis/release-please-action@[0-9a-f]{40}([[:space:]]|$)' \
    "$workflow" || rule workflow-pin
grep -Eq '^    timeout-minutes: 10$' "$workflow" || rule workflow-timeout

exit 0
