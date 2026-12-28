#!/bin/sh
# Witness for the release flow: the release-please config validator and the one
# version axis. It needs no GitHub access.
#
# The config half copies the tracked config, manifest and workflow into a
# scratch tree, plants one defect, and asserts the validator reports the typed
# rule that fired. The axis half (added with the axis checker) proves the tag,
# notes and changelog agreement and the pre-publish refusal. The notes half
# applies a local copy of release-please's updater rule to the tracked notes and
# runs the required-gate checks on the result.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"
validator=$root/tools/check-release-config.sh
axis=$root/tools/check-version-axis.sh
notes=$root/tools/check-release-notes.sh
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
    cp "$root/VERSION" "$tree/VERSION"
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
    package["extra-files"] = [
        "RELEASE-NOTES.md",
        "packaging/ovadrive_libretro.info.in",
    ]
elif mode == "extra-files-missing":
    del package["extra-files"]
elif mode == "extra-files-elsewhere":
    config["extra-files"] = ["packaging/ovadrive_libretro.info.in"]
elif mode == "manifest":
    with open(tree + "/VERSION", encoding="utf-8") as handle:
        live = handle.read().strip()
    # Plant a manifest value that disagrees with VERSION, whatever it is.
    manifest = {".": "0.0.0" if live != "0.0.0" else "9.9.9"}
elif mode == "workflow-trigger":
    workflow = workflow.replace("    branches: [main]\n", "    branches: [dev]\n", 1)
elif mode == "workflow-jobs":
    workflow = workflow.rstrip("\n") + (
        "\n\n  extra:\n    runs-on: ubuntu-latest\n"
        "    timeout-minutes: 5\n    steps:\n      - run: 'true'\n"
    )
elif mode == "workflow-job-name":
    workflow = workflow.replace("  release-please:\n", "  release:\n", 1)
elif mode == "workflow-token":
    workflow = workflow.replace(
        "token: ${{ steps.app-token.outputs.token || secrets.RELEASE_PLEASE_TOKEN || github.token }}",
        "token: ${{ github.token }}",
        1,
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
    force-tag-creation bootstrap-sha extra-files extra-files-missing manifest \
    workflow-trigger workflow-jobs workflow-job-name workflow-token \
    workflow-permissions workflow-pin workflow-timeout; do
    case $mode in
        extra-files-missing) rule=extra-files ;;
        *) rule=$mode ;;
    esac
    tree=$(make_tree "config-$mode")
    mutate_tree "$tree" "$mode"
    expect_rule "$tree" "$rule"
    pass "release-config-$mode"
done

# A second extra-files key outside the one allowed entry fails the same rule.
tree=$(make_tree config-extra-files-elsewhere)
mutate_tree "$tree" extra-files-elsewhere
expect_rule "$tree" extra-files

# ---- tools/check-version-axis.sh ----

version=$(sed -n '1p' "$root/VERSION")
axis_tree=$scratch/axis
mkdir -p "$axis_tree"
cp "$root/VERSION" "$root/RELEASE-NOTES.md" "$axis_tree/"
printf '## [%s](https://example.invalid) (2026-12-21)\n' "$version" \
    >"$axis_tree/CHANGELOG.md"

# A matching tag, notes and changelog pass.
if ! (cd "$axis_tree" && sh "$axis" --tag "v$version") \
    >"$scratch/axis.log" 2>&1; then
    cat "$scratch/axis.log" >&2
    fail "the axis check rejected a matching tag, notes and changelog"
fi
pass version-axis-clean

# An empty --tag= is a usage error, not a silent skip of the tag comparison.
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag= 2>&1) || axis_status=$?
if [ "$axis_status" -ne 2 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=usage'; then
    fail "the axis check accepted an empty --tag=: $axis_out"
fi
pass version-axis-empty-tag

# A notes sentence that ends with the version and a period passes; a digit
# continuation (0.6.01) is still rejected as a different version.
printf 'This package reports version %s.\n' "$version" \
    >"$axis_tree/RELEASE-NOTES.md"
if ! (cd "$axis_tree" && sh "$axis" --tag "v$version") \
    >"$scratch/axis-period.log" 2>&1; then
    cat "$scratch/axis-period.log" >&2
    fail "the axis check rejected a notes sentence ending in the version and a period"
fi
printf 'This package reports version %s1.\n' "$version" \
    >"$axis_tree/RELEASE-NOTES.md"
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag "v$version" 2>&1) || axis_status=$?
if [ "$axis_status" -ne 1 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=notes'; then
    fail "the axis check accepted a version inside a longer number: $axis_out"
fi
pass version-axis-notes-period
cp "$root/RELEASE-NOTES.md" "$axis_tree/RELEASE-NOTES.md"

# A tag other than v$VERSION fails version-axis=tag.
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag v9.9.9 2>&1) || axis_status=$?
if [ "$axis_status" -ne 1 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=tag'; then
    fail "the axis check did not report version-axis=tag: $axis_out"
fi
pass version-axis-tag

# A notes file that does not name VERSION fails version-axis=notes.
printf '# Release notes\nNo version here.\n' >"$axis_tree/RELEASE-NOTES.md"
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag "v$version" 2>&1) || axis_status=$?
if [ "$axis_status" -ne 1 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=notes'; then
    fail "the axis check did not report version-axis=notes: $axis_out"
fi
pass version-axis-notes
cp "$root/RELEASE-NOTES.md" "$axis_tree/RELEASE-NOTES.md"

# A top changelog heading that is not VERSION fails version-axis=changelog.
printf '## [9.9.9](https://example.invalid) (2026-12-21)\n' >"$axis_tree/CHANGELOG.md"
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag "v$version" 2>&1) || axis_status=$?
if [ "$axis_status" -ne 1 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=changelog'; then
    fail "the axis check did not report version-axis=changelog: $axis_out"
fi
pass version-axis-changelog

# A missing changelog is a typed skip before the release PR and a failure at
# publish (--require-changelog).
rm "$axis_tree/CHANGELOG.md"
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag "v$version" 2>&1) || axis_status=$?
if [ "$axis_status" -ne 0 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=skipped no-changelog'; then
    fail "the axis check did not skip a missing changelog: $axis_out"
fi
axis_status=0
axis_out=$(cd "$axis_tree" && sh "$axis" --tag "v$version" \
    --require-changelog 2>&1) || axis_status=$?
if [ "$axis_status" -ne 1 ] ||
    ! printf '%s\n' "$axis_out" | grep -qx 'version-axis=changelog'; then
    fail "the axis check did not fail a missing changelog at publish: $axis_out"
fi
pass version-axis-skip

# ---- release-please rewrites the notes ----

# apply_release_please FILE VERSION: a local copy of the rule in release-please
# 17.3.0 src/updaters/generic.ts (the version locked by the pinned
# release-please-action v4.4.1), for the "version" scope only. It is not the
# hosted updater. JavaScript's \d and \w match ASCII only, hence re.ASCII.
apply_release_please() {
    python3 -I - "$1" "$2" <<'PY'
import re
import sys

path, version = sys.argv[1], sys.argv[2]

SCOPES = r"(major|minor|patch|version-date|version|date)"
NUMBER = re.compile(
    r"(\d+)\.(\d+)\.(\d+)(-([\w.]+))?(\+([-\w.]+))?", re.ASCII)
INLINE = re.compile(r"x-release-please-" + SCOPES, re.ASCII)
START = re.compile(r"x-release-please-start-" + SCOPES, re.ASCII)
END = re.compile(r"x-release-please-end", re.ASCII)


def replace(line, scope):
    if scope != "version":
        raise SystemExit("unsupported updater scope: " + scope)
    return NUMBER.sub(lambda _: version, line, count=1)


with open(path, encoding="utf-8", newline="") as handle:
    content = handle.read()

lines = []
block = None
for line in re.split(r"\r?\n", content):
    inline = INLINE.search(line)
    if inline:
        lines.append(replace(line, inline.group(1)))
    elif block:
        lines.append(replace(line, block))
        if END.search(line):
            block = None
    else:
        start = START.search(line)
        if start:
            block = start.group(1)
        lines.append(line)

with open(path, "w", encoding="utf-8", newline="") as handle:
    handle.write("\n".join(lines))
PY
}

# notes_tree NAME VERSION: a scratch root with the tracked notes and VERSION.
notes_tree() {
    tree=$scratch/$1
    rm -rf "$tree"
    mkdir -p "$tree"
    cp "$root/RELEASE-NOTES.md" "$tree/RELEASE-NOTES.md"
    printf '%s\n' "$2" >"$tree/VERSION"
    printf '%s' "$tree"
}

# expect_notes_rule TREE RULE: the notes checker must fail with the typed rule.
expect_notes_rule() {
    status=0
    output=$(sh "$notes" "$1" 2>&1) || status=$?
    [ "$status" -eq 1 ] ||
        fail "the notes check returned $status for $2, want 1: $output"
    printf '%s\n' "$output" | grep -qx "notes-rule=$2" ||
        fail "the notes check did not report notes-rule=$2: $output"
}

# The next patch version, as release-please would propose for a fix.
next=${version%.*}.$((${version##*.} + 1))

# Updated by the rule, the notes pass the checks the required gate runs.
tree=$(notes_tree notes-bumped "$next")
apply_release_please "$tree/RELEASE-NOTES.md" "$next" ||
    fail "the updater copy failed on the tracked notes"
sh "$notes" "$tree" >"$scratch/notes.log" 2>&1 || {
    cat "$scratch/notes.log" >&2
    fail "the notes check rejected the bumped notes"
}
ROOT=$tree sh "$axis" --tag "v$next" >"$scratch/notes-axis.log" 2>&1 || {
    cat "$scratch/notes-axis.log" >&2
    fail "the axis check rejected the bumped notes"
}
if grep -Fq "$version" "$tree/RELEASE-NOTES.md"; then
    fail "the bumped notes still name $version"
fi
sed 's/^[[:space:]]*//; s/[[:space:]]*$//' "$tree/RELEASE-NOTES.md" |
    grep -Fxq "version=$next" ||
    fail "the bumped notes lack the line version=$next"
pass release-notes-bumped

# Left alone while VERSION moves on, the notes are still refused.
tree=$(notes_tree notes-bumped-stale "$next")
expect_notes_rule "$tree" notes-version
pass release-notes-bumped-stale

# ---- a version the updater would leave stale or damage ----

marker='<!-- x-release-please-version -->'

# plant_line NAME TEXT: the current notes with one line appended.
plant_line() {
    tree=$(notes_tree "$1" "$version")
    printf '\n%s\n' "$2" >>"$tree/RELEASE-NOTES.md"
    printf '%s' "$tree"
}

# plant_edit NAME SCRIPT: the current notes passed through one sed script.
plant_edit() {
    tree=$(notes_tree "$1" "$version")
    sed "$2" "$root/RELEASE-NOTES.md" >"$tree/RELEASE-NOTES.md"
    printf '%s' "$tree"
}

# An annotated version other than VERSION.
tree=$(plant_line notes-stale-literal "Earlier package 0.0.1. $marker")
expect_notes_rule "$tree" notes-updatable
pass release-notes-stale-literal

# No marker at all, and a block that never closes.
tree=$(plant_edit notes-unannotated 's/<!-- x-release-please[a-z-]* -->//g')
expect_notes_rule "$tree" notes-updatable
tree=$(plant_edit notes-unclosed-block '/x-release-please-end/d')
expect_notes_rule "$tree" notes-updatable
# A marker of another scope would rewrite something other than the version.
tree=$(plant_line notes-other-scope '<!-- x-release-please-version-date -->')
expect_notes_rule "$tree" notes-updatable
pass release-notes-unannotated

# The updater reads a "-suffix" as a prerelease tag and would eat it.
for suffixed in "ovadrive-preview-$version-linux-x86_64.tar.gz" \
    "$version+build" "$version.1"; do
    tree=$(plant_line notes-suffixed-version "$suffixed $marker")
    expect_notes_rule "$tree" notes-updatable
done
pass release-notes-suffixed-version

# Only the first version on a line is rewritten.
tree=$(plant_line notes-two-versions "From $version to $version. $marker")
expect_notes_rule "$tree" notes-updatable
pass release-notes-two-versions

# Another platform, a filename of another shape, and no version= line.
tree=$(plant_edit notes-archive-platform \
    's/-linux-x86_64[.]tar/-darwin-arm64.tar/')
expect_notes_rule "$tree" notes-archive-name
tree=$(plant_line notes-archive-other 'Also `ovadrive-preview-latest.tar.gz`.')
expect_notes_rule "$tree" notes-archive-name
tree=$(plant_edit notes-archive-version-line 's/version=/release=/')
expect_notes_rule "$tree" notes-archive-name
pass release-notes-archive-name
tree=$(plant_edit notes-archive-no-command '/sha256sum/d')
expect_notes_rule "$tree" notes-archive-name
pass release-notes-archive-no-command
