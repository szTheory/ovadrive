#!/bin/sh
# Witness for the release flow: the release-please config validator and the one
# version axis. It needs no GitHub access.
#
# The config half copies the tracked config, manifest and workflow into a
# scratch tree, plants one defect, and asserts the validator reports the typed
# rule that fired. The axis half (added with the axis checker) proves the tag,
# notes and changelog agreement and the pre-publish refusal.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
validator=$root/tools/check-release-config.sh
scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-release-flow-witness.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

fail() {
    printf 'release-flow-witness: %s\n' "$1" >&2
    exit 1
}

pass() { printf 'pass %s\n' "$1"; }

# make_tree NAME: a scratch root with a clean copy of the release-please files.
make_tree() {
    tree=$scratch/$1
    rm -rf "$tree"
    mkdir -p "$tree/.github/workflows"
    cp "$root/release-please-config.json" "$tree/release-please-config.json"
    cp "$root/.release-please-manifest.json" "$tree/.release-please-manifest.json"
    cp "$root/.github/workflows/release-please.yml" \
        "$tree/.github/workflows/release-please.yml"
    printf '%s' "$tree"
}

# mutate_tree TREE MODE: write one planted config defect into the copy.
mutate_tree() {
    python3 -I - "$1" "$2" <<'PY'
import json
import sys

tree, mode = sys.argv[1], sys.argv[2]
config_path = tree + "/release-please-config.json"
manifest_path = tree + "/.release-please-manifest.json"
workflow_path = tree + "/.github/workflows/release-please.yml"

with open(config_path, encoding="utf-8") as handle:
    config = json.load(handle)
with open(manifest_path, encoding="utf-8") as handle:
    manifest = json.load(handle)
with open(workflow_path, encoding="utf-8") as handle:
    workflow = handle.read()

package = config["packages"]["."]
if mode == "json":
    with open(config_path, "w", encoding="utf-8") as handle:
        handle.write("{not json\n")
    sys.exit(0)
elif mode == "packages":
    config["packages"]["extra"] = dict(package)
elif mode == "release-type":
    package["release-type"] = "node"
elif mode == "version-file":
    package["version-file"] = "package.json"
elif mode == "include-v-in-tag":
    package["include-v-in-tag"] = False
elif mode == "draft":
    package["draft"] = False
elif mode == "force-tag-creation":
    package["force-tag-creation"] = False
elif mode == "bootstrap-sha":
    config["bootstrap-sha"] = "0" * 40
elif mode == "extra-files":
    package["extra-files"] = ["packaging/ovadrive_libretro.info.in"]
elif mode == "manifest":
    manifest = {".": "0.6.0"}
elif mode == "workflow-trigger":
    workflow = workflow.replace("    branches: [main]\n", "    branches: [dev]\n", 1)
elif mode == "workflow-jobs":
    workflow = workflow.rstrip("\n") + (
        "\n\n  extra:\n    runs-on: ubuntu-latest\n"
        "    timeout-minutes: 5\n    steps:\n      - run: 'true'\n"
    )
elif mode == "workflow-permissions":
    workflow = workflow.replace("  pull-requests: write\n", "", 1)
elif mode == "workflow-pin":
    workflow = workflow.replace(
        "googleapis/release-please-action@5c625bfb5d1ff62eadeeb3772007f7f66fdcf071",
        "googleapis/release-please-action@v4",
        1,
    )
elif mode == "workflow-timeout":
    workflow = workflow.replace("    timeout-minutes: 10\n", "    timeout-minutes: 20\n", 1)
else:
    raise SystemExit("unknown mutation: " + mode)

with open(config_path, "w", encoding="utf-8") as handle:
    json.dump(config, handle)
with open(manifest_path, "w", encoding="utf-8") as handle:
    json.dump(manifest, handle)
with open(workflow_path, "w", encoding="utf-8") as handle:
    handle.write(workflow)
PY
}

# expect_rule TREE RULE: the validator must fail with the typed rule.
expect_rule() {
    status=0
    output=$(sh "$validator" "$1" 2>&1) || status=$?
    [ "$status" -eq 1 ] ||
        fail "the validator returned $status for $2, want 1: $output"
    printf '%s\n' "$output" | grep -qx "release-config-rule=$2" ||
        fail "the validator did not report release-config-rule=$2: $output"
}

# The real tree passes, and so does a clean copy.
sh "$validator" "$root" || fail "the validator rejected the real tree"
tree=$(make_tree clean)
sh "$validator" "$tree" || fail "the validator rejected a clean copy"
pass release-config-clean

for mode in json packages release-type version-file include-v-in-tag draft \
    force-tag-creation bootstrap-sha extra-files manifest workflow-trigger \
    workflow-jobs workflow-permissions workflow-pin workflow-timeout; do
    tree=$(make_tree "config-$mode")
    mutate_tree "$tree" "$mode"
    expect_rule "$tree" "$mode"
    pass "release-config-$mode"
done
