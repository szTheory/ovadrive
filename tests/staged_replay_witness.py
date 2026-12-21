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
    parser.add_argument("--driver")
    parser.add_argument("--ovb")
    parser.add_argument("--json-out")
    args = parser.parse_args(argv)

    harness = load_harness()
    status = 0
    # The default witness (no bounds/schema flag) is the tracer.
    default_tracer = (args.ovb and args.driver and not args.bounds
                      and not args.schema)
    if args.tracer or default_tracer:
        if not args.driver or not args.ovb:
            return fail("replay-tracer-authored: --driver and --ovb required")
        status |= run_tracer(args, harness)
    if args.bounds:
        status |= run_bounds(args, harness)
    if args.schema:
        status |= run_schema(args, harness)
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


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
