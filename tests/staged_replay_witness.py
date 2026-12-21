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

# Importing the harness must not write __pycache__ into the tracked tree.
sys.dont_write_bytecode = True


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
    if args.tracer:
        if not args.driver or not args.ovb:
            return fail("replay-tracer-authored: --driver and --ovb required")
        status |= run_tracer(args, harness)
    if args.bounds:
        status |= run_bounds(args, harness)
    if args.schema:
        status |= run_schema(args, harness)
    return status


# Placeholders completed by the deadline/overflow and schema cases.
def run_bounds(args, harness):  # pragma: no cover - replaced below
    return fail("replay-bounds: not implemented")


def run_schema(args, harness):  # pragma: no cover - replaced below
    return fail("replay-schema: not implemented")


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
