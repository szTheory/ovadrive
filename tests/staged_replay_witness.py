#!/usr/bin/env python3
"""Public synthetic witness for the staged replay harness and driver.

Every case is authored: no retail media and no firmware is needed. The tracer
generates or accepts an authored OVABOOT1 container, runs the harness end to
end and asserts exactly one schema-valid JSON line. Later cases cover the
deadline/process-group kill, the stdout bound, the schema match and the pinned
constants.
"""

import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

# Importing the harness must not write __pycache__ into the tracked tree.
sys.dont_write_bytecode = True

# A stub that forks a grandchild, records both PIDs and sleeps past any bound.
HANG_STUB = """
import os, sys, time
pid = os.getpid()
child = os.fork()
if child == 0:
    time.sleep(60)
    os._exit(0)
with open(sys.argv[1], "w") as handle:
    handle.write("%d %d\\n" % (pid, child))
time.sleep(60)
"""

# A stub that floods stdout with 1 MiB.
FLOOD_STUB = """
import sys
sys.stdout.buffer.write(b"x" * (1024 * 1024))
sys.stdout.buffer.flush()
"""


def repo_root():
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_harness():
    sys.path.insert(0, os.path.join(repo_root(), "tools"))
    import staged_replay  # noqa: E402  (path is set above)

    return staged_replay


def fail(message):
    sys.stderr.write("not ok - %s\n" % message)
    return 1


def run_tracer(args, harness):
    repo = repo_root()
    state_dir = os.path.join(repo, ".local", "replay", "tracer-%d" % os.getpid())
    try:
        argv = [
            sys.executable,
            os.path.join(repo, "tools", "staged_replay.py"),
            "--driver", args.driver,
            "--ovb", args.ovb,
            "--frames", "1",
            "--state-dir", state_dir,
        ]
        proc = subprocess.run(argv, capture_output=True, text=True, timeout=120)
        if proc.returncode != 0:
            sys.stderr.write(proc.stderr)
            return fail("replay-tracer-authored: harness exited %d"
                        % proc.returncode)
        lines = [line for line in proc.stdout.splitlines() if line.strip()]
        if len(lines) != 1:
            return fail("replay-tracer-authored: %d lines" % len(lines))
        line = lines[0]
        try:
            row = json.loads(line)
        except ValueError:
            return fail("replay-tracer-authored: not JSON")
        expected_keys = {"schema", "admission", "boot", "frame", "stop",
                         "blocker", "counts"}
        if set(row) != expected_keys:
            return fail("replay-tracer-authored: key set %r" % sorted(row))
        if row["schema"] != "ovadrive-replay/1":
            return fail("replay-tracer-authored: schema")
        if row["admission"] != "data-read":
            return fail("replay-tracer-authored: admission")
        if row["boot"] != "attempted":
            return fail("replay-tracer-authored: boot")
        if row["frame"] not in {"none", "backdrop", "bios-menu"}:
            return fail("replay-tracer-authored: frame")
        if row["stop"] != "screen-not-reached":
            return fail("replay-tracer-authored: stop")
        if row["blocker"] != "boot-not-entered":
            return fail("replay-tracer-authored: blocker")
        if set(row["counts"]) != {"frames", "sectors"}:
            return fail("replay-tracer-authored: counts keys")
        for value in row["counts"].values():
            if value not in harness.BUCKETS:
                return fail("replay-tracer-authored: count %r" % value)
        rest = {k: v for k, v in row.items() if k != "schema"}
        if "/" in json.dumps(rest):
            return fail("replay-tracer-authored: a path or separator leaked")
        if args.json_out:
            with open(args.json_out, "w", encoding="utf-8") as handle:
                handle.write(line + "\n")
        print("pass replay-tracer-authored")
        return 0
    finally:
        shutil.rmtree(state_dir, ignore_errors=True)


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--tracer", action="store_true")
    parser.add_argument("--bounds", action="store_true")
    parser.add_argument("--schema", action="store_true")
    parser.add_argument("--classifier", action="store_true")
    parser.add_argument("--driver")
    parser.add_argument("--ovb")
    parser.add_argument("--json-out")
    args = parser.parse_args(argv)

    harness = load_harness()
    status = 0
    # The default witness (no bounds/schema/classifier flag) is the tracer.
    default_tracer = (args.ovb and args.driver and not args.bounds
                      and not args.schema and not args.classifier)
    if args.tracer or default_tracer:
        if not args.driver or not args.ovb:
            return fail("replay-tracer-authored: --driver and --ovb required")
        status |= run_tracer(args, harness)
    if args.bounds:
        status |= run_bounds(args, harness)
    if args.schema:
        status |= run_schema(args, harness)
    if args.classifier:
        status |= run_classifier(args, harness)
    return status


def wait_gone(pids, timeout):
    """Poll until every pid is gone (ProcessLookupError), or the timeout ends."""
    deadline = time.monotonic() + timeout
    remaining = list(pids)
    while remaining and time.monotonic() < deadline:
        alive = []
        for pid in remaining:
            try:
                os.kill(pid, 0)
                alive.append(pid)
            except ProcessLookupError:
                pass
            except PermissionError:
                alive.append(pid)
        remaining = alive
        if remaining:
            time.sleep(0.05)
    return not remaining


def check_deadline_kill(harness, scratch):
    """A hanging child and its grandchild are killed on the deadline."""
    pidfile = os.path.join(scratch, "pids")
    stub = os.path.join(scratch, "hang.py")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(HANG_STUB)
    try:
        harness.run_bounded_child([sys.executable, stub, pidfile], 1500, 65536)
    except harness.ReplayError as error:
        if error.reason != "deadline":
            return fail("replay-deadline-kill: reason %r" % error.reason)
    else:
        return fail("replay-deadline-kill: no deadline raised")
    try:
        with open(pidfile, encoding="utf-8") as handle:
            pids = [int(field) for field in handle.read().split()]
    except OSError:
        return fail("replay-deadline-kill: no pid file")
    if len(pids) != 2:
        return fail("replay-deadline-kill: %d pids" % len(pids))
    if not wait_gone(pids, 5.0):
        return fail("replay-deadline-kill: a PID survived")
    print("pass replay-deadline-kill")
    return 0


def check_stdout_overflow(harness, scratch):
    """A 1 MiB stdout flood is refused and the process group is killed."""
    stub = os.path.join(scratch, "flood.py")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(FLOOD_STUB)
    try:
        harness.run_bounded_child([sys.executable, stub], 5000, 65536)
    except harness.ReplayError as error:
        if error.reason != "stdout-overflow":
            return fail("replay-stdout-overflow: reason %r" % error.reason)
    else:
        return fail("replay-stdout-overflow: no overflow raised")
    print("pass replay-stdout-overflow")
    return 0


def check_deadline_chain(harness, args):
    """The pinned constants match and the driver/harness refuse a bad chain."""
    source = os.path.join(repo_root(), "tools", "replay-driver.c")
    with open(source, encoding="utf-8") as handle:
        text = handle.read()
    if "MAX_RUN_MS UINT32_C(120000)" not in text:
        return fail("replay-deadline-chain: MAX_RUN_MS")
    if "WATCHDOG_SECONDS 130U" not in text:
        return fail("replay-deadline-chain: WATCHDOG_SECONDS")
    if harness.DEFAULT_DEADLINE_MS != 150000:
        return fail("replay-deadline-chain: DEFAULT_DEADLINE_MS")
    if harness.STDOUT_LIMIT != 65536:
        return fail("replay-deadline-chain: STDOUT_LIMIT")
    # The harness refuses a production deadline at or below 130000 ms.
    cli = [
        sys.executable, os.path.join(repo_root(), "tools", "staged_replay.py"),
        "--ovb", os.path.join(os.sep, "nonexistent"),
        "--deadline-ms", "120000",
    ]
    proc = subprocess.run(cli, capture_output=True, text=True)
    if proc.returncode == 0 or "replay=error reason=deadline-chain" not in proc.stderr:
        return fail("replay-deadline-chain: harness accepted a short deadline")
    # The driver refuses an over-budget --ms, attempts or frame limit.
    if args.driver:
        dummy = os.path.join(os.sep, "nonexistent")
        for tail in (["10", "120001", "--frames", "1", "--ovb"],
                     ["200000001", "1000", "--frames", "1", "--ovb"],
                     ["10", "1000", "--frames", "10001", "--ovb"]):
            proc = subprocess.run(
                [args.driver, "--replay", dummy] + tail,
                capture_output=True, text=True,
            )
            if proc.returncode == 0 or "reason=usage" not in proc.stdout:
                return fail("replay-deadline-chain: driver accepted %r" % tail)
    print("pass replay-deadline-chain")
    return 0


def run_bounds(args, harness):
    scratch = tempfile.mkdtemp(prefix="ovadrive-replay-bounds-")
    try:
        status = 0
        status |= check_deadline_kill(harness, scratch)
        status |= check_stdout_overflow(harness, scratch)
        status |= check_deadline_chain(harness, args)
        return status
    finally:
        shutil.rmtree(scratch, ignore_errors=True)


def run_schema(args, harness):
    """The checked-in schema file matches the harness constants exactly."""
    path = os.path.join(repo_root(), "tests", "replay-schema.txt")
    try:
        with open(path, encoding="utf-8") as handle:
            raw = handle.read()
    except OSError:
        return fail("replay-schema: missing file")
    lines = raw.splitlines()
    if any(line.strip() == "" for line in lines):
        return fail("replay-schema: blank line")
    spec = {}
    for line in lines:
        if "=" not in line:
            return fail("replay-schema: malformed line")
        key, value = line.split("=", 1)
        if key in spec:
            return fail("replay-schema: duplicate %s" % key)
        spec[key] = value
    expected = {
        "schema": harness.SCHEMA,
        "keys": ",".join(harness.KEYS),
        "counts_keys": ",".join(harness.COUNTS_KEYS),
        "admission": "|".join(harness.ADMISSION),
        "boot": "|".join(harness.BOOT),
        "frame": "|".join(harness.FRAME),
        "stop": "|".join(harness.STOP),
        "blocker": "|".join(harness.BLOCKER),
        "bucket": "|".join(harness.BUCKETS),
        "rank-admission": "<".join(harness.ADMISSION),
        "rank-boot": "<".join(harness.BOOT),
        "rank-frame": "<".join(harness.FRAME),
    }
    for key, value in expected.items():
        if spec.get(key) != value:
            return fail("replay-schema: %s differs" % key)
    extra = set(spec) - set(expected)
    if extra:
        return fail("replay-schema: extra keys %r" % sorted(extra))
    print("pass replay-schema")
    return 0


def expected_row(admission, boot, frame, stop, blocker, frames="0",
                 sectors="0"):
    """The exact classifier row for a positive case."""
    return {
        "schema": "ovadrive-replay/1",
        "admission": admission,
        "boot": boot,
        "frame": frame,
        "stop": stop,
        "blocker": blocker,
        "counts": {"frames": frames, "sectors": sectors},
    }


def data_read_evidence(**overrides):
    """A complete data-read evidence dict with the given overrides."""
    evidence = {
        "admitted": 1,
        "data_read": 1,
        "ram_entered": 0,
        "ram_returned": 0,
        "frames": 0,
        "frame_nonuniform": 0,
        "drive_sectors": 0,
        "outcome": "reached",
    }
    evidence.update(overrides)
    return evidence


def check_closed_axes(harness):
    """Every closed axis is derived from evidence and exact rows match."""
    cases = [
        ({"admitted": 0, "data_read": 0},
         expected_row("refused", "not-attempted", "none", "none",
                      "admission-refused")),
        ({"admitted": 1, "data_read": 0},
         expected_row("cue-admitted", "not-attempted", "none", "none",
                      "data-read-failed")),
        (data_read_evidence(outcome="budget-exhausted"),
         expected_row("data-read", "attempted", "none", "deadline", "deadline")),
        (data_read_evidence(ram_entered=1, frames=1),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "1-99", "0")),
        (data_read_evidence(ram_entered=1, ram_returned=1, frames=1,
                            frame_nonuniform=1),
         expected_row("data-read", "returned", "bios-menu", "screen-not-reached",
                      "screen-predicate-absent", "1-99", "0")),
        (data_read_evidence(frames=1, frame_nonuniform=1),
         expected_row("data-read", "attempted", "bios-menu", "screen-not-reached",
                      "boot-not-entered", "1-99", "0")),
        (data_read_evidence(outcome="guest-stop", fault="unmapped-io",
                            **{"drive-command": "0x1a", "atn": "1"}),
         expected_row("data-read", "attempted", "none", "drive-refused",
                      "drive-refused")),
        (data_read_evidence(outcome="guest-stop", fault="unmapped-io",
                            register="0x0b"),
         expected_row("data-read", "attempted", "none", "kestrel-unimplemented",
                      "kestrel-unimplemented")),
        (data_read_evidence(outcome="guest-stop", fault="unsupported-opcode"),
         expected_row("data-read", "attempted", "none", "guest-fault",
                      "guest-fault")),
        # An unknown fault is a guest fault, never a silent pass.
        (data_read_evidence(outcome="guest-stop", fault="unknown-cause"),
         expected_row("data-read", "attempted", "none", "guest-fault",
                      "guest-fault")),
        # The bucket boundaries.
        (data_read_evidence(ram_entered=1, frames=99, drive_sectors=99),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "1-99", "1-99")),
        (data_read_evidence(ram_entered=1, frames=100, drive_sectors=100),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "100-999", "100-999")),
        (data_read_evidence(ram_entered=1, frames=999, drive_sectors=999),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "100-999", "100-999")),
        (data_read_evidence(ram_entered=1, frames=1000, drive_sectors=1000),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "1000-9999", "1000-9999")),
        (data_read_evidence(ram_entered=1, frames=10000, drive_sectors=10000),
         expected_row("data-read", "entered", "backdrop", "screen-not-reached",
                      "bios-menu-not-reached", "10000+", "10000+")),
    ]
    for evidence, expected in cases:
        try:
            row = harness.classify(evidence)
        except harness.ReplayError as error:
            return fail("replay-classifier-closed-axes: unexpected %r"
                        % error.reason)
        if row != expected:
            return fail("replay-classifier-closed-axes: %r != %r"
                        % (row, expected))
    print("pass replay-classifier-closed-axes")
    return 0


def check_inconsistent(harness):
    """Every inconsistent or self-reported record is refused with its token."""
    cases = [
        ({"admitted": 1, "data_read": 0, "ram_entered": 1},
         "inconsistent-boot-without-data-read"),
        ({"admitted": 1, "data_read": 0, "ram_returned": 1},
         "inconsistent-boot-without-data-read"),
        ({"admitted": 1, "data_read": 0, "frames": 1},
         "inconsistent-boot-without-data-read"),
        ({"admitted": 1, "data_read": 0, "frame_nonuniform": 1},
         "inconsistent-boot-without-data-read"),
        ({"admitted": 1, "data_read": 0, "game_screen": 1},
         "inconsistent-frame-without-data-read"),
        ({"admitted": 0, "data_read": 0, "frames": 1},
         "inconsistent-boot-without-data-read"),
        (data_read_evidence(ram_returned=1),
         "inconsistent-return-without-entry"),
        (data_read_evidence(outcome="mystery"), "inconsistent-outcome"),
        ({"admitted": 2, "data_read": 0}, "driver-protocol"),
        (data_read_evidence(rung="first-scene"), "driver-protocol"),
    ]
    for evidence, reason in cases:
        try:
            harness.classify(evidence)
        except harness.ReplayError as error:
            if error.reason != reason:
                return fail("replay-classifier-inconsistent-boot: %r != %r"
                            % (error.reason, reason))
        else:
            return fail("replay-classifier-inconsistent-boot: accepted %r"
                        % evidence)
    print("pass replay-classifier-inconsistent-boot")
    return 0


def check_no_game_screen(harness):
    """A game-screen claim is refused and no positive row emits it."""
    try:
        harness.classify(data_read_evidence(game_screen=1))
    except harness.ReplayError as error:
        if error.reason != "game-screen-predicate-absent":
            return fail("replay-classifier-no-game-screen: %r" % error.reason)
    else:
        return fail("replay-classifier-no-game-screen: accepted a game screen")
    # Every reachable positive frame is one of the three non-game values.
    for frames, nonuniform in ((0, 0), (1, 0), (1, 1)):
        row = harness.classify(data_read_evidence(frames=frames,
                                                  frame_nonuniform=nonuniform))
        if row["frame"] == "game-screen":
            return fail("replay-classifier-no-game-screen: emitted game-screen")
    print("pass replay-classifier-no-game-screen")
    return 0


def check_blocker_precedence(harness):
    """The blocker precedence is pinned for every reachable rung."""
    cases = [
        ({"admitted": 0, "data_read": 0}, "admission-refused"),
        ({"admitted": 1, "data_read": 0}, "data-read-failed"),
        (data_read_evidence(ram_entered=1, ram_returned=1, frames=1,
                            frame_nonuniform=1, outcome="budget-exhausted"),
         "deadline"),
        (data_read_evidence(ram_entered=1, ram_returned=1, frames=1,
                            frame_nonuniform=1, outcome="guest-stop",
                            fault="unmapped-io",
                            **{"drive-command": "0x1a", "atn": "1"}),
         "drive-refused"),
        (data_read_evidence(ram_entered=1, ram_returned=1, frames=1,
                            frame_nonuniform=1, outcome="guest-stop",
                            fault="unmapped-io", register="0x0b"),
         "kestrel-unimplemented"),
        (data_read_evidence(ram_entered=1, ram_returned=1, frames=1,
                            frame_nonuniform=1, outcome="guest-stop",
                            fault="unsupported-opcode"),
         "guest-fault"),
        (data_read_evidence(frames=1, frame_nonuniform=1), "boot-not-entered"),
        (data_read_evidence(ram_entered=1), "frame-not-composed"),
        (data_read_evidence(ram_entered=1, frames=1), "bios-menu-not-reached"),
        (data_read_evidence(ram_entered=1, frames=1, frame_nonuniform=1),
         "screen-predicate-absent"),
    ]
    for evidence, blocker in cases:
        row = harness.classify(evidence)
        if row["blocker"] != blocker:
            return fail("replay-classifier-blocker-precedence: %r != %r"
                        % (row["blocker"], blocker))
    print("pass replay-classifier-blocker-precedence")
    return 0


def run_classifier(args, harness):
    status = 0
    status |= check_closed_axes(harness)
    status |= check_inconsistent(harness)
    status |= check_no_game_screen(harness)
    status |= check_blocker_precedence(harness)
    return status


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
