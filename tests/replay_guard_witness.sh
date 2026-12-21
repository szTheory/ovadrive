#!/bin/sh
# Authored guard witness for the staged replay harness (Phase 22, REPLAY-03).
#
# It drives the harness CLI with public authored inputs only: a state directory
# outside <repo>/.local/ must be refused, a symlink must never be followed, a
# CI real-disc run must carry --private and a dated authority record, an
# authored --ovb run must stay green in CI, and every created directory must be
# 0700 with every staged file 0600. No retail value and no path is printed.
#
# Usage: tests/replay_guard_witness.sh <driver> <ovb>
set -eu

usage() {
    printf 'usage: %s <driver> <ovb>\n' "$0" >&2
    exit 2
}

[ "$#" -eq 2 ] || usage
driver=$1
ovb=$2
repo=$(git rev-parse --show-toplevel)
harness=$repo/tools/staged_replay.py
python=${PYTHON:-python3}

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-replay-guard.XXXXXX")
local_replay=$repo/.local/replay
auth_dir=$repo/.local/authority
mkdir -p "$local_replay" "$auth_dir"
link_name=$local_replay/guard-link-$$
auth_name=$auth_dir/v0.6-replay-2026-12-21-$$.md
auth_undated=$auth_dir/v0.6-replay-test-$$.md
state_ci=$local_replay/guard-ci-$$
state_auth=$local_replay/guard-auth-$$
state_mode=$local_replay/guard-mode-$$
floor_refused=$local_replay/guard-floor-$$
floor_authored=$local_replay/guard-floor-authored-$$
cleanup() {
    rm -rf "$scratch" "$link_name" "$auth_name" "$auth_undated" \
        "$floor_refused" "$floor_authored" "$state_ci" "$state_auth" \
        "$state_mode"
}
trap cleanup EXIT HUP INT TERM

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | awk '{print $1}'
    else
        shasum -a 256 "$1" | awk '{print $1}'
    fi
}

mode_of() {
    case $(uname -s) in
        Darwin) stat -f %Lp "$1" ;;
        *) stat -c %a "$1" ;;
    esac
}

# expect_refusal NAME REASONS COMMAND...: the command must fail with a typed
# reason matching the extended regex REASONS. Nothing captured is echoed.
expect_refusal() {
    expect_name=$1
    expect_reasons=$2
    shift 2
    expect_status=0
    "$@" >"$scratch/$expect_name.out" 2>"$scratch/$expect_name.err" ||
        expect_status=$?
    if [ "$expect_status" -eq 0 ]; then
        printf 'guard case %s did not refuse\n' "$expect_name" >&2
        exit 1
    fi
    if ! grep -Eq "^replay=error reason=($expect_reasons)$" \
        "$scratch/$expect_name.err"; then
        printf 'guard case %s did not name reason=%s\n' \
            "$expect_name" "$expect_reasons" >&2
        exit 1
    fi
}

# expect_one_line NAME COMMAND...: the command must exit 0 and print exactly one
# valid JSON line.
expect_one_line() {
    expect_name=$1
    shift
    expect_status=0
    "$@" >"$scratch/$expect_name.out" 2>"$scratch/$expect_name.err" ||
        expect_status=$?
    if [ "$expect_status" -ne 0 ]; then
        printf 'guard case %s failed\n' "$expect_name" >&2
        exit 1
    fi
    expect_lines=$(grep -c . "$scratch/$expect_name.out" || true)
    if [ "$expect_lines" -ne 1 ]; then
        printf 'guard case %s emitted %s lines\n' \
            "$expect_name" "$expect_lines" >&2
        exit 1
    fi
    if ! "$python" -I -c \
        'import json,sys; json.loads(open(sys.argv[1], encoding="utf-8").read())' \
        "$scratch/$expect_name.out"; then
        printf 'guard case %s did not emit JSON\n' "$expect_name" >&2
        exit 1
    fi
}

# The public authored inputs: a one-track MODE1/2352 cue and its image, a cue
# whose FILE names a symlink, and a cue with a parent-relative FILE token.
mkdir -p "$scratch/disc" "$scratch/cue-link" "$scratch/cue-parent"
dd if=/dev/zero of="$scratch/disc/disc.bin" bs=2352 count=2 2>/dev/null
printf 'FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n' \
    >"$scratch/disc/disc.cue"
dd if=/dev/zero of="$scratch/cue-link/real.bin" bs=2352 count=2 2>/dev/null
ln -s real.bin "$scratch/cue-link/link.bin"
printf 'FILE "link.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n' \
    >"$scratch/cue-link/link.cue"
printf 'FILE "../x.bin" BINARY\n  TRACK 01 MODE1/2352\n    INDEX 01 00:00:00\n' \
    >"$scratch/cue-parent/bad.cue"
absent_bios=$scratch/absent-bios.bin

# A state directory outside .local/ is refused before anything is created.
expect_refusal local-containment local-containment \
    env -u CI "$python" "$harness" --driver "$driver" --ovb "$ovb" \
    --state-dir "$scratch/outside"
printf 'pass replay-guard-local-containment\n'

# A symlink under .local/replay/ pointing outside is refused, a cue whose FILE
# names a symlink is refused, and an unsafe parent-relative FILE token is
# refused. The harness never follows the link and never echoes a path.
ln -s "$scratch/outside" "$link_name"
expect_refusal symlink-state 'symlink|local-containment' \
    env -u CI "$python" "$harness" --driver "$driver" --ovb "$ovb" \
    --state-dir "$link_name"
expect_refusal symlink-file symlink \
    env -u CI "$python" "$harness" --driver "$driver" \
    --disc "$scratch/cue-link/link.cue" --bios "$absent_bios" \
    --state-dir "$state_ci"
expect_refusal parent-token cue-token \
    env -u CI "$python" "$harness" --driver "$driver" \
    --disc "$scratch/cue-parent/bad.cue" --bios "$absent_bios" \
    --state-dir "$state_ci"
printf 'pass replay-guard-symlink\n'

# In CI an authored --ovb run is public: no --private is needed and it prints
# one JSON line. The authored container is not the authorized disc, so it runs
# against its own conservative floor rather than the tracked real-disc claim.
# The created state directory and its staged parent are 0700.
printf '{"schema":"ovadrive-rung-floor/1","admission":"data-read","boot":"not-attempted","frame":"none","blocker":"boot-not-entered"}\n' \
    >"$floor_authored"
expect_one_line ci-ovb \
    env CI=1 "$python" "$harness" --driver "$driver" --ovb "$ovb" \
    --floor "$floor_authored" --state-dir "$state_ci"
[ "$(mode_of "$state_ci")" = 700 ] || {
    printf '%s\n' 'guard case ci-ovb: state directory is not 0700' >&2
    exit 1
}
[ "$(mode_of "$state_ci/staged")" = 700 ] || {
    printf '%s\n' 'guard case ci-ovb: staged directory is not 0700' >&2
    exit 1
}

# In CI a real-disc run without --private is refused, and --private without a
# dated authority record is refused. The planted record is mode 0600 and is
# removed by the trap.
expect_refusal ci-without-private ci-without-private \
    env CI=1 "$python" "$harness" --driver "$driver" \
    --disc "$scratch/disc/disc.cue" --bios "$absent_bios" \
    --state-dir "$state_ci"
printf 'pass replay-guard-ci-without-private\n'

expect_refusal no-authority no-authority \
    env CI=1 "$python" "$harness" --driver "$driver" \
    --disc "$scratch/disc/disc.cue" --bios "$absent_bios" --private \
    --state-dir "$state_ci"
printf 'pass replay-guard-no-authority\n'

# The planted dated record lets the CI private run proceed on the authored
# single-track cue. The driver refuses the absent BIOS, so the harness prints
# one admission-refused JSON line: the guard, not the boot, is under test. The
# floor is lowered to the refused rung for this case only, so the ledger's
# rung-regressed rule (which would refuse an admitted-then-refused run) does
# not mask the authority gate under test.
printf '{"schema":"ovadrive-rung-floor/1","admission":"refused","boot":"not-attempted","frame":"none","blocker":"admission-refused"}\n' \
    >"$floor_refused"
cue_sha=$(sha256_of "$scratch/disc/disc.cue")
printf 'date=2026-12-21\ncue=%s\ncue-sha256=%s\n' \
    "$scratch/disc/disc.cue" "$cue_sha" >"$auth_name"
chmod 600 "$auth_name"

# An undated record (a name without the milestone date) is refused even with
# matching fields: the date is part of the grant.
printf 'date=2026-12-21\ncue=%s\ncue-sha256=%s\n' \
    "$scratch/disc/disc.cue" "$cue_sha" >"$auth_undated"
chmod 600 "$auth_undated"
expect_refusal undated-record no-authority \
    env CI=1 "$python" "$harness" --driver "$driver" \
    --disc "$scratch/disc/disc.cue" --bios "$absent_bios" --private \
    --authority "$auth_undated" --state-dir "$state_ci"
printf 'pass replay-guard-undated-record\n'

expect_one_line ci-authority \
    env CI=1 "$python" "$harness" --driver "$driver" \
    --disc "$scratch/disc/disc.cue" --bios "$absent_bios" --private \
    --authority "$auth_name" --floor "$floor_refused" \
    --state-dir "$state_auth"

# A staged file is 0600 and every directory the staging path creates is 0700.
"$python" -I - "$harness" "$state_mode" "$ovb" <<'PY'
import importlib.util
import os
import stat
import sys

sys.dont_write_bytecode = True
spec = importlib.util.spec_from_file_location("sr", sys.argv[1])
harness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(harness)
os.umask(0o077)
state = harness.ensure_local(sys.argv[2])
os.makedirs(state, mode=0o700)
stage = harness.ensure_local(os.path.join(state, "staged", "mode"))
os.makedirs(stage, mode=0o700)
staged = harness.stage_ovb(sys.argv[3], stage)
for path in (state, os.path.join(state, "staged"), stage):
    if stat.S_IMODE(os.stat(path).st_mode) != 0o700:
        raise SystemExit("directory mode")
if stat.S_IMODE(os.stat(staged).st_mode) != 0o600:
    raise SystemExit("file mode")
PY
printf 'pass replay-guard-mode\n'
