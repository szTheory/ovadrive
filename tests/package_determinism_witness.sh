#!/bin/sh
# Witness for the deterministic archive, the one versioned archive name and the
# capture's archive glob.
#
# It is portable: it needs Python 3 (or `python`) and neither GNU tar nor
# sha256sum, so the same file runs on Linux, macOS and Windows. Every case
# prints one `pass <name>` line; the canonical gate records that set.
set -eu

# --fast runs only the positive half, for the local fast path. The canonical
# gate runs every case, including the planted controls.
fast=no
case ${1:-} in
    --fast) fast=yes ;;
    '') ;;
    *)
        printf '%s\n' 'usage: package_determinism_witness.sh [--fast]' >&2
        exit 2
        ;;
esac

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
cd "$root"

PYTHON=${PYTHON:-python3}
command -v "$PYTHON" >/dev/null 2>&1 || PYTHON=python
command -v "$PYTHON" >/dev/null 2>&1 || {
    printf '%s\n' 'package-determinism-witness: python3 or python is required' >&2
    exit 1
}

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-package-determinism.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

fail() {
    printf 'package-determinism-witness: %s\n' "$1" >&2
    exit 1
}

pass() { printf 'pass %s\n' "$1"; }

sha256_file() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{ print $1 }'
    elif command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | awk '{ print $1 }'
    else
        "$PYTHON" -I -c \
            'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' \
            "$1"
    fi
}

# --- determinism ---------------------------------------------------------
stage=$scratch/stage
mkdir -p "$stage"
printf 'alpha\n' >"$stage/alpha.txt"
printf 'beta\n' >"$stage/beta.txt"

archive_a=$scratch/a.tar.gz
archive_b=$scratch/b.tar.gz

"$PYTHON" -I tools/deterministic-archive.py "$stage" "$archive_a" \
    beta.txt alpha.txt

# Different file and directory mtimes between the two builds must not change
# the bytes.
touch -t 200101010000 "$stage/alpha.txt"
touch -t 202002020000 "$stage/beta.txt"
touch -t 202002020000 "$stage"
"$PYTHON" -I tools/deterministic-archive.py "$stage" "$archive_b" \
    beta.txt alpha.txt

[ "$(sha256_file "$archive_a")" = "$(sha256_file "$archive_b")" ] ||
    fail "two builds of the same stage produced different digests"
pass deterministic-two-builds

"$PYTHON" -I - "$archive_a" <<'PY' || fail "the archive members are not sorted"
import sys
import tarfile

with tarfile.open(sys.argv[1]) as tar:
    names = [member.name for member in tar.getmembers()]
if names != ["alpha.txt", "beta.txt"]:
    raise SystemExit("members=%r" % names)
PY
pass deterministic-sorted-members

"$PYTHON" -I - "$archive_a" <<'PY' || fail "a member has a nonzero owner"
import sys
import tarfile

with tarfile.open(sys.argv[1]) as tar:
    for member in tar.getmembers():
        if (member.uid, member.gid, member.uname, member.gname) != (0, 0, "", ""):
            raise SystemExit("%s owner=%r" % (member.name, (member.uid, member.gid, member.uname, member.gname)))
PY
pass deterministic-zero-owner

"$PYTHON" -I - "$archive_a" <<'PY' || fail "a member is not dated 1970-01-01"
import sys
import tarfile

with tarfile.open(sys.argv[1]) as tar:
    for member in tar.getmembers():
        if member.mtime != 0:
            raise SystemExit("%s mtime=%r" % (member.name, member.mtime))
        if member.type != tarfile.REGTYPE:
            raise SystemExit("%s type=%r" % (member.name, member.type))
        if member.mode != 0o644:
            raise SystemExit("%s mode=%r" % (member.name, oct(member.mode)))
PY
pass deterministic-epoch-mtime

"$PYTHON" -I - "$archive_a" <<'PY' || fail "the gzip header carries a name or timestamp"
import sys

header = open(sys.argv[1], "rb").read(10)
if header[:2] != b"\x1f\x8b":
    raise SystemExit("not gzip: %r" % header[:2])
if header[3] & 0x08:
    raise SystemExit("gzip FNAME flag is set")
if header[4:8] != b"\x00\x00\x00\x00":
    raise SystemExit("gzip mtime=%r" % header[4:8])
PY
pass deterministic-gzip-header

# --- the one versioned name ---------------------------------------------
version=$(sed -n '1p' VERSION)
name=$(sh tools/archive-name.sh)
[ "$name" = "ovadrive-preview-$version-linux-x86_64.tar.gz" ] ||
    fail "the name helper printed '$name'"
pass archive-name-versioned

if [ "$fast" = no ]; then
    name_status=0
    name_out=$(sh tools/archive-name.sh --platform darwin-arm64 2>&1) || name_status=$?
    [ "$name_status" -eq 1 ] || fail "the name helper accepted an unsupported platform"
    [ "$name_out" = 'archive-name=platform' ] ||
        fail "the platform refusal is not typed: $name_out"
    pass archive-name-platform-refused
fi

# --- the capture's single-archive glob ----------------------------------
single=$scratch/single
mkdir -p "$single"
: >"$single/ovadrive-preview-9.9.9-linux-x86_64.tar.gz"
found=$("$PYTHON" -I - "$single" <<'PY'
import pathlib
import runpy
import sys

namespace = runpy.run_path("tools/retroarch-capture.py")
print(namespace["find_archive"](pathlib.Path(sys.argv[1])).name)
PY
)
[ "$found" = 'ovadrive-preview-9.9.9-linux-x86_64.tar.gz' ] ||
    fail "the capture glob did not return the single archive: $found"
pass capture-glob-single-archive

if [ "$fast" = no ]; then
    two=$scratch/two
    mkdir -p "$two"
    : >"$two/ovadrive-preview-1-linux-x86_64.tar.gz"
    : >"$two/ovadrive-preview-2-linux-x86_64.tar.gz"
    glob_status=0
    glob_out=$("$PYTHON" -I - "$two" <<'PY' 2>&1
import pathlib
import runpy
import sys

namespace = runpy.run_path("tools/retroarch-capture.py")
namespace["find_archive"](pathlib.Path(sys.argv[1]))
PY
) || glob_status=$?
    [ "$glob_status" -ne 0 ] || fail "the capture glob accepted two archives"
    printf '%s\n' "$glob_out" | grep -Fq 'exactly one archive' ||
        fail "the two-archive refusal is not typed: $glob_out"
    pass capture-glob-two-archives-refused
fi

if [ "$fast" = no ]; then
    # --- the single-source archive-name check ---------------------------
    tree=$scratch/archive-name-tree
    mkdir -p "$tree/tools" "$tree/.github/workflows"
    cp tools/*.sh tools/*.py "$tree/tools/"
    cp .github/workflows/* "$tree/.github/workflows/"
    if ! sh tools/check-archive-name.sh "$tree" >"$scratch/archive-name.log" 2>&1; then
        cat "$scratch/archive-name.log" >&2
        fail "the single-source check rejected a clean scratch tree"
    fi
    pass archive-name-single-source-clean

    planted='ovadrive-preview-0.0.0-linux-x86_64.tar.gz'
    printf 'asset=%s\n' "$planted" >"$tree/tools/planted.sh"
    second_status=0
    second_out=$(sh tools/check-archive-name.sh "$tree" 2>&1) || second_status=$?
    [ "$second_status" -eq 1 ] ||
        fail "the single-source check accepted a planted literal"
    [ "$second_out" = 'archive-name=second-literal' ] ||
        fail "the planted literal was not typed: $second_out"
    rm "$tree/tools/planted.sh"
    sh tools/check-archive-name.sh "$tree" >/dev/null 2>&1 ||
        fail "the single-source check failed after the planted literal was removed"
    pass archive-name-second-literal-refused
fi
