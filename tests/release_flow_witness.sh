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
cd "$root"
validator=$root/tools/check-release-config.sh
axis=$root/tools/check-version-axis.sh
publish=$root/tools/publish-release.sh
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
    package["extra-files"] = ["packaging/ovadrive_libretro.info.in"]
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
        "          token: ${{ secrets.RELEASE_PLEASE_TOKEN || github.token }}\n",
        "",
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
    force-tag-creation bootstrap-sha extra-files manifest workflow-trigger \
    workflow-jobs workflow-job-name workflow-token workflow-permissions \
    workflow-pin workflow-timeout; do
    tree=$(make_tree "config-$mode")
    mutate_tree "$tree" "$mode"
    expect_rule "$tree" "$mode"
    pass "release-config-$mode"
done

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

# The publish script runs the axis check before any release call, then fills the
# release-please draft and promotes it, refuses a published release and creates
# a draft when none exists. The stub gh answers `release view` from STUB_VIEW.
pub=$scratch/publish
mkdir -p "$pub/good"
asset=ovadrive-preview-linux-x86_64.tar.gz
printf 'authored stand-in archive\n' >"$pub/good/$asset"
if command -v sha256sum >/dev/null 2>&1; then
    digest=$(sha256sum "$pub/good/$asset")
else
    digest=$(shasum -a 256 "$pub/good/$asset")
fi
digest=${digest%% *}
printf '%s  %s\n' "$digest" "$asset" >"$pub/good/$asset.sha256"
printf 'Source revision: abc123\nArchive SHA-256: %s\n' "$digest" \
    >"$pub/good/$asset.evidence.txt"
printf '## [%s](https://example.invalid) (2026-12-21)\n' "$version" \
    >"$pub/changelog.md"
cat >"$pub/gh" <<'STUB'
#!/bin/sh
printf '%s\n' "$*" >>"$STUB_LOG"
if [ "$1" = release ] && [ "$2" = view ]; then
    case ${STUB_VIEW:-absent} in
        draft) printf '%s\n' '{"databaseId":7,"isDraft":true}' ;;
        published) printf '%s\n' '{"databaseId":7,"isDraft":false}' ;;
        *) printf '%s\n' 'release not found' >&2; exit 1 ;;
    esac
fi
exit 0
STUB
chmod +x "$pub/gh"

# publish_run VIEW: run the publish script against the stub, capturing status
# and output. The stub log is cleared first.
publish_run() {
    rm -f "$pub/stub.log"
    : >"$pub/stub.log"
    pub_status=0
    pub_out=$(GH="$pub/gh" STUB_LOG="$pub/stub.log" STUB_VIEW="$1" \
        GH_TOKEN=invalid GITHUB_REPOSITORY=example.invalid/none \
        GITHUB_SHA=abc123 GITHUB_REF=refs/heads/main DRY_RUN=false \
        TAG="v$version" CHANGELOG_FILE="$pub/changelog.md" \
        sh "$publish" "$pub/good" 2>&1) || pub_status=$?
}

viewline="release view v$version --repo example.invalid/none --json databaseId,isDraft"
createline="release create v$version --repo example.invalid/none --target abc123 --draft --prerelease --title Ovadrive v$version --notes-file RELEASE-NOTES.md $pub/good/$asset $pub/good/$asset.sha256 $pub/good/$asset.evidence.txt"
uploadline="release upload v$version $pub/good/$asset $pub/good/$asset.sha256 $pub/good/$asset.evidence.txt --repo example.invalid/none --clobber"
editline="release edit v$version --repo example.invalid/none --title Ovadrive v$version --notes-file RELEASE-NOTES.md --draft=false --prerelease --latest=false"

# A tag that does not match VERSION is refused before any release call.
rm -f "$pub/stub.log"
: >"$pub/stub.log"
pub_status=0
pub_out=$(GH="$pub/gh" STUB_LOG="$pub/stub.log" STUB_VIEW=absent GH_TOKEN=invalid \
    GITHUB_REPOSITORY=example.invalid/none GITHUB_SHA=abc123 \
    GITHUB_REF=refs/heads/main DRY_RUN=false TAG=v9.9.9 \
    CHANGELOG_FILE="$pub/changelog.md" \
    sh "$publish" "$pub/good" 2>&1) || pub_status=$?
if [ "$pub_status" -ne 1 ] ||
    ! printf '%s\n' "$pub_out" | grep -qx 'version-axis=tag'; then
    fail "publish did not refuse a tag mismatch: $pub_out"
fi
[ ! -s "$pub/stub.log" ] || fail "publish called gh before the axis check"
pass version-axis-publish-refused

# A release-please draft is filled and promoted, never created twice.
publish_run draft
[ "$pub_status" -eq 0 ] || fail "publish failed on a draft: $pub_out"
[ "$(cat "$pub/stub.log")" = "$viewline
$uploadline
$editline" ] || fail "the draft path did not upload, edit and skip create"
pass release-flow-publish-draft

# A published release is refused and nothing is written.
publish_run published
if [ "$pub_status" -ne 1 ] ||
    ! printf '%s\n' "$pub_out" | grep -qx 'publish=release-already-published'; then
    fail "publish did not refuse a published release: $pub_out"
fi
[ "$(cat "$pub/stub.log")" = "$viewline" ] ||
    fail "publish wrote to a published release"
pass release-flow-publish-published

# No release creates the draft as before.
publish_run absent
[ "$pub_status" -eq 0 ] || fail "publish failed when no release exists: $pub_out"
[ "$(cat "$pub/stub.log")" = "$viewline
$createline" ] || fail "the absent path did not create a draft"
pass release-flow-publish-absent

# The release title is the fixed form and the body is the reviewed notes file.
grep -Fq 'Ovadrive $TAG' "$publish" ||
    fail "the release title is not the fixed form Ovadrive \$TAG"
grep -Fq -- '--notes-file "$notes"' "$publish" ||
    fail "the release body is not the reviewed notes file"
pass version-axis-title
