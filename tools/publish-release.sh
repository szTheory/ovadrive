#!/bin/sh
# Usage: publish-release.sh ASSET_DIR
# Verifies the downloaded assets, then creates the draft release. Reads TAG,
# DRY_RUN (true or false), GITHUB_REF, GITHUB_SHA and GITHUB_REPOSITORY. GH
# names the creation command (default gh). NOTES_FILE names the release body,
# defaulting to the tracked RELEASE-NOTES.md at the repository root; the gate
# sets it to exercise the missing-notes refusal. The release workflow runs this.
set -eu

script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)

refuse() {
    printf 'publish=%s\n' "$1"
    exit 1
}

dir=${1:?usage: publish-release.sh ASSET_DIR}
archive=ovadrive-preview-linux-x86_64.tar.gz
checksum=$archive.sha256
evidence=$archive.evidence.txt

[ -s "$dir/$archive" ] || refuse missing-archive
[ -s "$dir/$checksum" ] || refuse missing-checksum
[ -s "$dir/$evidence" ] || refuse missing-evidence

read -r digest named <"$dir/$checksum" || refuse bad-checksum-file
[ "$named" = "$archive" ] || refuse checksum-names-other-file
if command -v sha256sum >/dev/null 2>&1; then
    actual=$(sha256sum "$dir/$archive")
else
    actual=$(shasum -a 256 "$dir/$archive")
fi
[ "${actual%% *}" = "$digest" ] || refuse digest-mismatch
grep -qx "Archive SHA-256: $digest" "$dir/$evidence" ||
    refuse evidence-digest-mismatch
grep -qx "Source revision: ${GITHUB_SHA:?}" "$dir/$evidence" ||
    refuse evidence-revision-mismatch

notes=${NOTES_FILE:-RELEASE-NOTES.md}
[ -f "$notes" ] && [ -s "$notes" ] || refuse missing-notes

# One version axis: the tag, VERSION, the changelog and the notes must agree
# before any release write. CHANGELOG_FILE is inherited when the caller sets it.
ROOT=$(CDPATH= cd -- "$script_dir/.." && pwd) \
    sh "$script_dir/check-version-axis.sh" --tag "${TAG:?}" --require-changelog

case ${DRY_RUN:-} in
    true)
        echo "publish=dry-run"
        exit 0
        ;;
    false) ;;
    *) refuse bad-dry-run ;;
esac
[ "${GITHUB_REF:-}" = refs/heads/main ] || refuse refused-ref

"${GH:-gh}" release create "${TAG:?}" --repo "${GITHUB_REPOSITORY:?}" \
    --target "$GITHUB_SHA" --draft --prerelease --title "Ovadrive $TAG" \
    --notes-file "$notes" "$dir/$archive" "$dir/$checksum" "$dir/$evidence"
