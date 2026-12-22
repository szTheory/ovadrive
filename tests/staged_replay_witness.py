#!/usr/bin/env python3
"""Public synthetic witness for the staged replay harness and driver.

Every case is authored: no retail media and no firmware is needed. The tracer
generates or accepts an authored OVABOOT1 container, runs the harness end to
end and asserts exactly one schema-valid JSON line. Later cases cover the
deadline/process-group kill, the stdout bound, the schema match and the pinned
constants.
"""

import argparse
import hashlib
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

# A stub driver that emits different evidence on its second invocation.
DISAGREE_STUB = '''#!/usr/bin/env python3
import os
path = os.environ["STUB_COUNTER"]
try:
    count = int(open(path, encoding="utf-8").read().strip())
except (OSError, ValueError):
    count = 0
with open(path, "w", encoding="utf-8") as handle:
    handle.write(str(count + 1))
base = ("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=1 "
        "frame_nonuniform=0 drive_sectors=0 attempts=1")
if count == 0:
    print(base + " outcome=reached")
else:
    print("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=0 "
          "frame_nonuniform=0 drive_sectors=0 outcome=budget-exhausted "
          "attempts=1")
'''

# A stub driver that records its argv and emits one data-read evidence line.
RECORD_STUB = '''#!/usr/bin/env python3
import os
import sys
with open(os.environ["STUB_ARGV"], "w", encoding="utf-8") as handle:
    handle.write("\\n".join(sys.argv))
print("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=1 "
      "frame_nonuniform=0 drive_sectors=0 outcome=reached attempts=1")
'''


# A stub driver for the screen harness: it emits a predicate-true screen, a
# predicate-false second run when STUB_DISAGREE is set, and a false baseline.
SCREEN_STUB = '''#!/usr/bin/env python3
import os, sys
args = sys.argv[1:]
frames = 2
baseline = None
for i, a in enumerate(args):
    if a == "--frames":
        frames = int(args[i + 1])
    if a == "--baseline":
        baseline = args[i + 1]
layers = "vdc-a=0,vdc-b=0,bg0=0,bg1=0,bg2=0,bg3=0,rainbow=0"
if baseline is not None:
    print("admitted=1 data_read=0 ram_entered=0 ram_returned=0 frames=%d "
          "frame_nonuniform=0 drive_sectors=0 outcome=reached baseline=%s "
          "predicate_met=0 predicate_stable=0 predicate_frame=%d "
          "boot_before_predicate=0 game_screen=0 renderer=none layers=%s "
          "attempts=1" % (frames, baseline, frames, layers))
    sys.exit(0)
path = os.environ.get("STUB_COUNTER")
count = 0
if path:
    try:
        count = int(open(path, encoding="utf-8").read().strip())
    except (OSError, ValueError):
        count = 0
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(str(count + 1))
if os.environ.get("STUB_DISAGREE") and count == 1:
    print("admitted=1 data_read=1 ram_entered=1 ram_returned=1 frames=%d "
          "frame_nonuniform=0 drive_sectors=0 outcome=reached "
          "predicate_met=0 predicate_stable=0 predicate_frame=%d "
          "boot_before_predicate=0 game_screen=0 renderer=none layers=%s "
          "attempts=1" % (frames, frames, layers))
else:
    print("admitted=1 data_read=1 ram_entered=1 ram_returned=1 frames=%d "
          "frame_nonuniform=1 drive_sectors=0 outcome=reached game_screen=1 "
          "predicate_met=1 predicate_stable=1 predicate_frame=%d "
          "boot_before_predicate=1 renderer=king-bg0 layers=%s attempts=1"
          % (frames, frames, layers))
'''


# A stub driver for the input-authority case: it reports one named-input flip.
INPUT_STUB = '''#!/usr/bin/env python3
print("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=1 "
      "frame_nonuniform=0 drive_sectors=0 outcome=reached "
      "input_flip=1 input_before=1 input_after=1 input_button=up attempts=1")
'''

# A stub driver for the non-reached screen case: the frame looks like a
# game-screen claim but the run ends on the attempt budget.
NONREACHED_SCREEN_STUB = '''#!/usr/bin/env python3
import sys
args = sys.argv[1:]
frames = 2
baseline = None
for i, a in enumerate(args):
    if a == "--frames":
        frames = int(args[i + 1])
    if a == "--baseline":
        baseline = args[i + 1]
layers = "vdc-a=0,vdc-b=0,bg0=1,bg1=0,bg2=0,bg3=0,rainbow=0"
if baseline is not None:
    print("admitted=1 data_read=0 ram_entered=0 ram_returned=0 frames=%d "
          "frame_nonuniform=0 drive_sectors=0 outcome=reached baseline=%s "
          "predicate_met=0 predicate_stable=0 predicate_frame=%d "
          "boot_before_predicate=0 game_screen=0 renderer=none layers=%s "
          "attempts=1" % (frames, baseline, frames, layers))
else:
    print("admitted=1 data_read=1 ram_entered=1 ram_returned=1 frames=%d "
          "frame_nonuniform=1 drive_sectors=0 outcome=budget-exhausted "
          "game_screen=1 predicate_met=1 predicate_stable=1 "
          "predicate_frame=%d boot_before_predicate=1 renderer=king-bg0 "
          "layers=%s attempts=1" % (frames, frames, layers))
'''

# A stub driver for the private input controls: it records each invocation's
# argv and reports a flip only when --input is present.
INPUT_RECORD_STUB = '''#!/usr/bin/env python3
import os, sys
args = sys.argv[1:]
with open(os.environ["STUB_INPUT_RECORD"], "a", encoding="utf-8") as handle:
    handle.write(" ".join(args) + "\\n")
frames = 2
for i, a in enumerate(args):
    if a == "--frames":
        frames = int(args[i + 1])
if "--input" in args:
    print("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=%d "
          "frame_nonuniform=0 drive_sectors=0 outcome=reached "
          "input_flip=1 input_before=1 input_after=1 input_button=up "
          "attempts=1" % frames)
else:
    print("admitted=1 data_read=1 ram_entered=0 ram_returned=0 frames=%d "
          "frame_nonuniform=0 drive_sectors=0 outcome=reached "
          "input_flip=0 input_before=0 input_after=0 input_button=none "
          "attempts=1" % frames)
'''


# The authored input fixture's ROM and image geometry, copied from the machine
# constants the driver and the authored seam fixture share.
PCFX_ROM_BASE = 0xFFF00000
PCFX_ROM_SIZE = 0x00100000
PCFX_RESET_PC = 0xFFFFFFF0
AUTHORED_INPUT_PC = 0xFFFF8000
BOOT_MAGIC = b"PC-FX:Hu_CD-ROM "
INPUT_FRAME_DEFAULT = 8


def _emit_halfword(rom, address, value):
    offset = address - PCFX_ROM_BASE
    rom[offset] = value & 0xFF
    rom[offset + 1] = (value >> 8) & 0xFF


def _emit_instruction(rom, address, first, second):
    _emit_halfword(rom, address, first)
    _emit_halfword(rom, address + 2, second)


def _movea(rom, at, reg, value):
    _emit_instruction(rom, at, 0xA000 | ((reg & 31) << 5), value)
    return at + 4


def _out_h(rom, at, reg, port):
    _emit_instruction(rom, at, 0xF400 | ((reg & 31) << 5), port)
    return at + 4


def _in_h(rom, at, reg, port):
    _emit_instruction(rom, at, 0xE400 | ((reg & 31) << 5), port)
    return at + 4


def _andi(rom, at, reg1, reg2, value):
    _emit_instruction(rom, at,
                      (0x2D << 10) | ((reg2 & 31) << 5) | (reg1 & 31), value)
    return at + 4


def _write(rom, at, port, value):
    at = _movea(rom, at, 1, value)
    return _out_h(rom, at, 1, port)


def _bcond(rom, at, condition, target):
    displacement = target - at
    if displacement & 1 or displacement < -256 or displacement > 254:
        raise ValueError("branch out of range")
    _emit_halfword(rom, at,
                   0x8000 | ((condition & 15) << 9) | (displacement & 0x1FE))
    return at + 2


def _jr(rom, at, target):
    displacement = (target - at) & 0x03FFFFFE
    _emit_halfword(rom, at, 0xA800 | ((displacement >> 16) & 0x3FF))
    _emit_halfword(rom, at + 2, displacement & 0xFFFF)
    return at + 4


def _draw_bg0(rom, at, palette):
    """The authored BG0 window shared with the seam fixture's draw sequence."""
    at = _write(rom, at, 0x0600, 0x000D)
    at = _write(rom, at, 0x0604, 0x8000)
    at = _write(rom, at, 0x0606, 0x0004)
    at = _write(rom, at, 0x0600, 0x000E)
    for index in range(64):
        at = _write(rom, at, 0x0604, 0x0000 if index < 8 else 0x8080)
    for port, value in (
            (0x0600, 0x0020), (0x0604, 0x0000),
            (0x0600, 0x0021), (0x0604, 0x0020),
            (0x0600, 0x0022), (0x0604, 0x0000),
            (0x0600, 0x0023), (0x0604, 0x0020),
            (0x0600, 0x0012), (0x0604, 0x0001),
            (0x0600, 0x0015), (0x0604, 0x0001),
            (0x0600, 0x0016), (0x0604, 0x0001),
            (0x0600, 0x0010), (0x0604, 0x0005),
            (0x0600, 0x002C), (0x0604, 0x3333),
            (0x0600, 0x0030), (0x0604, 0x0000),
            (0x0600, 0x0031), (0x0604, 0x0000),
            (0x0600, 0x0013), (0x0604, 0x0000)):
        at = _write(rom, at, port, value)
    at = _write(rom, at, 0x0600, 0x0014)
    for index in range(8):
        at = _write(rom, at, 0x0604, index)
    for _ in range(8):
        at = _write(rom, at, 0x0604, 0x0100)
    for port, value in (
            (0x0300, 0x0001), (0x0304, 0x0000),
            (0x0300, 0x0002), (0x0304, palette),
            (0x0300, 0x0005), (0x0304, 0x0000),
            (0x0300, 0x0008), (0x0304, 0x0000),
            (0x0300, 0x0009), (0x0304, 0x0000),
            (0x0300, 0x0000), (0x0304, 0x0500)):
        at = _write(rom, at, port, value)
    return at


def _build_input_loader(mask):
    """A loader that draws BG0, polls the pad and recolours on one button."""
    rom = bytearray(PCFX_ROM_SIZE)
    _emit_instruction(rom, PCFX_RESET_PC, 0xABFF, 0x8010)
    at = _draw_bg0(rom, AUTHORED_INPUT_PC, 0x4088)
    loop = at
    at = _write(rom, at, 0x0000, 0x0001)
    wait = at
    at = _in_h(rom, at, 2, 0x0000)
    at = _andi(rom, at, 2, 2, 0x0008)
    at = _bcond(rom, at, 2, wait)
    at = _in_h(rom, at, 2, 0x0040)
    at = _andi(rom, at, 2, 2, mask)
    at = _bcond(rom, at, 2, loop)
    at = _write(rom, at, 0x0300, 0x0001)
    at = _write(rom, at, 0x0304, 0x0000)
    at = _write(rom, at, 0x0300, 0x0002)
    at = _write(rom, at, 0x0304, 0xC088)
    _jr(rom, at, at)
    return bytes(rom)


def _bcd(value):
    return ((value // 10) << 4) | (value % 10)


def _edc_compute(data):
    edc = 0
    for byte in data:
        edc ^= byte << 24
        for _ in range(8):
            if edc & 0x80000000:
                edc = ((edc << 1) ^ 0x8001801B) & 0xFFFFFFFF
            else:
                edc = (edc << 1) & 0xFFFFFFFF
    return edc


def _put_le32(buffer, offset, value):
    buffer[offset] = value & 0xFF
    buffer[offset + 1] = (value >> 8) & 0xFF
    buffer[offset + 2] = (value >> 16) & 0xFF
    buffer[offset + 3] = (value >> 24) & 0xFF


def _build_sector(lba):
    raw = bytearray(2352)
    for index in range(1, 11):
        raw[index] = 0xFF
    aba = lba + 150
    minute = aba // (75 * 60)
    second = (aba - minute * 75 * 60) // 75
    frame = aba - minute * 75 * 60 - second * 75
    raw[12] = _bcd(minute)
    raw[13] = _bcd(second)
    raw[14] = _bcd(frame)
    raw[15] = 0x01
    user = bytearray(2048)
    for index in range(2048):
        user[index] = (lba * 37 + index * 7 + 3) & 0xFF
    if lba == 0:
        user[:len(BOOT_MAGIC)] = BOOT_MAGIC
    elif lba == 1:
        _put_le32(user, 32, 2)
        _put_le32(user, 36, 2)
        _put_le32(user, 40, 0x8000)
        _put_le32(user, 44, 0x8000)
    raw[16:16 + 2048] = user
    _put_le32(raw, 2064, _edc_compute(raw[:2064]))
    return bytes(raw)


def _build_input_container(mask):
    image = b"".join(_build_sector(lba) for lba in range(4))
    loader = _build_input_loader(mask)
    header = bytearray(16)
    header[:8] = b"OVABOOT1"
    _put_le32(header, 8, len(loader))
    _put_le32(header, 12, len(image))
    return bytes(header) + loader + image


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
        os.makedirs(state_dir, mode=0o700, exist_ok=True)
        # The authored container is not the authorized disc, so it runs against
        # its own conservative floor rather than the tracked real-disc claim.
        floor = write_floor(state_dir, "floor.json", "data-read",
                            "not-attempted", "none", "boot-not-entered")
        argv = [
            sys.executable,
            os.path.join(repo, "tools", "staged_replay.py"),
            "--driver", args.driver,
            "--ovb", args.ovb,
            "--frames", "1",
            "--state-dir", state_dir,
            "--ledger", os.path.join(state_dir, "ledger.jsonl"),
            "--floor", floor,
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


def write_predicate(base, name, frame_min, stable_min):
    """Write a private predicate config under .local/replay/test-<pid>/."""
    path = os.path.join(base, name)
    with open(path, "w", encoding="utf-8") as handle:
        handle.write("schema=ovadrive-screen-predicate/1\n"
                     "frame-min=%d\nstable-min=%d\n" % (frame_min, stable_min))
    return path


def run_predicate_driver(harness, driver, ovb, frames, predicate):
    """Run the driver once with a private predicate and return its evidence."""
    proc = subprocess.run(
        [driver, "--replay", ovb, "200000000", "120000",
         "--frames", str(frames), "--ovb", "--screen-predicate", predicate],
        capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        return None
    return harness.parse_evidence(proc.stdout.encode())


def check_predicate_true(harness, args, base):
    """A stable, composed authored frame meets the registered predicate."""
    predicate = write_predicate(base, "predicate-true.json", 1, 1)
    evidence = run_predicate_driver(harness, args.driver, args.ovb, 2,
                                    predicate)
    if evidence is None:
        return fail("replay-predicate-true: the driver exited non-zero")
    if evidence.get("predicate_met") != 1:
        return fail("replay-predicate-true: predicate_met")
    if evidence.get("predicate_stable") != 1:
        return fail("replay-predicate-true: predicate_stable")
    print("pass replay-predicate-true")
    return 0


def check_predicate_false(harness, args, base):
    """A short window or a frame before the minimum is predicate-false."""
    short = write_predicate(base, "predicate-window.json", 1, 3)
    evidence = run_predicate_driver(harness, args.driver, args.ovb, 2, short)
    if evidence is None:
        return fail("replay-predicate-false: the driver exited non-zero")
    if evidence.get("predicate_met") != 0 or evidence.get("predicate_stable") != 0:
        return fail("replay-predicate-false: the short window met the predicate")
    early = write_predicate(base, "predicate-early.json", 3, 1)
    evidence = run_predicate_driver(harness, args.driver, args.ovb, 2, early)
    if evidence is None:
        return fail("replay-predicate-false: the driver exited non-zero")
    if evidence.get("predicate_met") != 0:
        return fail("replay-predicate-false: a frame before the minimum met it")
    print("pass replay-predicate-false")
    return 0


def check_predicate_provenance(harness, args, base):
    """The authored container never enters RAM, so it cannot claim a screen."""
    predicate = write_predicate(base, "predicate-provenance.json", 1, 1)
    evidence = run_predicate_driver(harness, args.driver, args.ovb, 2,
                                    predicate)
    if evidence is None:
        return fail("replay-predicate-provenance: the driver exited non-zero")
    if evidence.get("ram_entered") != 0 or evidence.get("ram_returned") != 0:
        return fail("replay-predicate-provenance: the container entered RAM")
    if evidence.get("boot_before_predicate") != 0:
        return fail("replay-predicate-provenance: provenance without RAM")
    if evidence.get("game_screen") != 0:
        return fail("replay-predicate-provenance: the driver claimed a screen")
    # Forcing the claim is refused by the classifier.
    claim = dict(evidence, game_screen=1)
    try:
        harness.classify(claim)
    except harness.ReplayError as error:
        if error.reason != "game-screen-without-provenance":
            return fail("replay-predicate-provenance: %r" % error.reason)
    else:
        return fail("replay-predicate-provenance: accepted a screen claim")
    print("pass replay-predicate-provenance")
    return 0


def check_screen_runs(harness, args, base, scratch):
    """The screen harness appends two rows on agreement and none on disagreement."""
    stub = os.path.join(scratch, "screen-driver.py")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(SCREEN_STUB)
    os.chmod(stub, 0o755)
    disc_dir = os.path.join(scratch, "screen-disc")
    os.makedirs(disc_dir)
    with open(os.path.join(disc_dir, "disc.bin"), "wb") as handle:
        handle.write(b"\0" * (2352 * 2))
    cue = os.path.join(disc_dir, "disc.cue")
    with open(cue, "w", encoding="utf-8") as handle:
        handle.write('FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n'
                     '    INDEX 01 00:00:00\n')
    bios = os.path.join(scratch, "screen-bios.bin")
    with open(bios, "wb") as handle:
        handle.write(b"\0" * (1024 * 1024))
    predicate = write_predicate(base, "predicate-screen.json", 2, 2)
    floor = write_floor(base, "screen-floor.json", "refused", "not-attempted",
                        "none", "admission-refused")
    authority_dir = os.path.join(repo_root(), ".local", "authority")
    os.makedirs(authority_dir, mode=0o700, exist_ok=True)
    authority = os.path.join(
        authority_dir,
        "v0.6-replay-%s-%d.md" % (harness.MILESTONE_DATE, os.getpid()))
    with open(cue, "rb") as handle:
        cue_sha = hashlib.sha256(handle.read()).hexdigest()
    with open(authority, "w", encoding="utf-8") as handle:
        handle.write("date=%s\ncue=%s\ncue-sha256=%s\n"
                     % (harness.MILESTONE_DATE, cue, cue_sha))
    os.chmod(authority, 0o600)
    try:
        for disagree in (False, True):
            counter = os.path.join(scratch, "screen-counter-%d" % disagree)
            ledger = os.path.join(base, "screen-%d.jsonl" % disagree)
            state = os.path.join(base, "screen-%d-state" % disagree)
            env = os.environ.copy()
            env["STUB_COUNTER"] = counter
            if disagree:
                env["STUB_DISAGREE"] = "1"
            proc = run_harness([
                "--driver", stub, "--disc", cue, "--bios", bios, "--private",
                "--authority", authority, "--screen", "--runs", "2",
                "--predicate", predicate, "--ledger", ledger,
                "--floor", floor, "--state-dir", state,
            ], env=env)
            rows = harness.read_ledger(ledger)
            if disagree:
                if proc.returncode == 0:
                    return fail("replay-screen-runs: a disagreement passed")
                if rows:
                    return fail("replay-screen-runs: a disagreement appended rows")
                if "phase=failed" not in proc.stderr:
                    return fail("replay-screen-runs: no phase=failed")
            else:
                if proc.returncode != 0:
                    sys.stderr.write(proc.stderr)
                    return fail("replay-screen-runs: the agreement failed")
                if len(rows) != 2:
                    return fail("replay-screen-runs: %d rows" % len(rows))
                if any(row["frame"] != "game-screen" for row in rows):
                    return fail("replay-screen-runs: not a game screen")
    finally:
        try:
            os.remove(authority)
        except OSError:
            pass
    print("pass replay-screen-runs")
    return 0


def run_input_driver(harness, driver, container, frame, token=None):
    """Run the driver on the authored input container and parse its evidence."""
    argv = [driver, "--replay", container, "200000000", "120000",
            "--frames", str(harness.input_frame_bound(frame)), "--ovb"]
    if token is not None:
        argv += ["--input", "%s@%d" % (token, frame)]
    proc = subprocess.run(argv, capture_output=True, text=True, timeout=120)
    if proc.returncode != 0:
        return None
    return harness.parse_evidence(proc.stdout.encode())


def check_input_flip(harness, args, container, frame):
    """One candidate button flips the authored window in two runs."""
    token = None
    for candidate in harness.PAD_TOKENS:
        first = run_input_driver(harness, args.driver, container, frame,
                                 candidate)
        second = run_input_driver(harness, args.driver, container, frame,
                                  candidate)
        if first is None or second is None:
            continue
        if first.get("input_flip") == 1 and second.get("input_flip") == 1:
            token = candidate
            break
    if token is None:
        return fail("replay-input-flip: input-fixture-no-response")
    with open(os.path.join(repo_root(), ".local", "replay", "input-frame"),
              "w", encoding="utf-8") as handle:
        handle.write("input-frame=%d\ninput-button=%s\n" % (frame, token))
    os.chmod(os.path.join(repo_root(), ".local", "replay", "input-frame"),
             0o600)
    print("pass replay-input-flip")
    return 0


def check_input_no_input(harness, args, container, frame):
    """Two no-input runs are identical and report no flip."""
    first = run_input_driver(harness, args.driver, container, frame)
    second = run_input_driver(harness, args.driver, container, frame)
    if first is None or second is None:
        return fail("replay-input-no-input-identical: the driver exited non-zero")
    if first.get("input_flip") != 0 or second.get("input_flip") != 0:
        return fail("replay-input-no-input-identical: a no-input run flipped")
    if first != second:
        return fail("replay-input-no-input-identical: the records differ")
    print("pass replay-input-no-input-identical")
    return 0


def check_input_different(harness, args, container, frame):
    """A different button does not flip the authored window."""
    evidence = run_input_driver(harness, args.driver, container, frame, "down")
    if evidence is None:
        return fail("replay-input-different-button: the driver exited non-zero")
    if evidence.get("input_flip") != 0:
        return fail("replay-input-different-button: a different button flipped")
    print("pass replay-input-different-button")
    return 0


def check_input_authority(harness, args, frame):
    """A private input run is refused without a matching dated scope line."""
    scratch = tempfile.mkdtemp(prefix="ovadrive-replay-input-")
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    try:
        stub = os.path.join(scratch, "input-driver.py")
        with open(stub, "w", encoding="utf-8") as handle:
            handle.write(INPUT_STUB)
        os.chmod(stub, 0o755)
        disc_dir = os.path.join(scratch, "disc")
        os.makedirs(disc_dir)
        with open(os.path.join(disc_dir, "disc.bin"), "wb") as handle:
            handle.write(b"\0" * (2352 * 2))
        cue = os.path.join(disc_dir, "disc.cue")
        with open(cue, "w", encoding="utf-8") as handle:
            handle.write('FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n'
                         '    INDEX 01 00:00:00\n')
        bios = os.path.join(scratch, "bios.bin")
        with open(bios, "wb") as handle:
            handle.write(b"\0" * (1024 * 1024))
        os.makedirs(base, mode=0o700, exist_ok=True)
        floor = write_floor(base, "input-floor.json", "refused",
                            "not-attempted", "none", "admission-refused")
        authority_dir = os.path.join(repo_root(), ".local", "authority")
        os.makedirs(authority_dir, mode=0o700, exist_ok=True)
        authority = os.path.join(
            authority_dir,
            "v0.6-replay-%s-%d.md" % (harness.MILESTONE_DATE, os.getpid()))
        with open(cue, "rb") as handle:
            cue_sha = hashlib.sha256(handle.read()).hexdigest()
        with open(authority, "w", encoding="utf-8") as handle:
            handle.write("date=%s\ncue=%s\ncue-sha256=%s\n"
                         % (harness.MILESTONE_DATE, cue, cue_sha))
        os.chmod(authority, 0o600)
        try:
            proc = run_harness([
                "--driver", stub, "--disc", cue, "--bios", bios, "--private",
                "--authority", authority, "--input", "up",
                "--input-frame", str(frame), "--ledger",
                os.path.join(base, "input-ledger.jsonl"), "--floor", floor,
                "--state-dir", os.path.join(base, "input-state"),
            ])
            if proc.returncode == 0 or "reason=no-authority" not in proc.stderr:
                return fail("replay-input-authority: accepted an unscoped input")
            with open(authority, "a", encoding="utf-8") as handle:
                handle.write("input=up\n"
                             "input-scope=one-named-input-at-fixed-frame\n"
                             "input-date=%s\n" % harness.MILESTONE_DATE)
            proc = run_harness([
                "--driver", stub, "--disc", cue, "--bios", bios, "--private",
                "--authority", authority, "--input", "up",
                "--input-frame", str(frame), "--ledger",
                os.path.join(base, "input-ledger.jsonl"), "--floor", floor,
                "--state-dir", os.path.join(base, "input-state2"),
            ])
            if proc.returncode != 0:
                sys.stderr.write(proc.stderr)
                return fail("replay-input-authority: the scoped input was refused")
            if "input=flip" not in proc.stderr:
                return fail("replay-input-authority: no typed input verdict")
        finally:
            try:
                os.remove(authority)
            except OSError:
                pass
        print("pass replay-input-authority")
        return 0
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
        shutil.rmtree(base, ignore_errors=True)


def check_input_config(harness, frame):
    """The witness records the private input config and reads it back."""
    path = os.path.join(repo_root(), ".local", "replay", "input-frame")
    try:
        with open(path, encoding="utf-8") as handle:
            fields = {}
            for line in handle:
                if "=" in line:
                    key, value = line.rstrip("\n").split("=", 1)
                    fields[key] = value
    except OSError:
        return fail("replay-input-config: no private config")
    if fields.get("input-frame") != str(frame):
        return fail("replay-input-config: wrong frame")
    if fields.get("input-button") not in harness.PAD_TOKENS:
        return fail("replay-input-config: wrong button")
    print("pass replay-input-config")
    return 0


def check_input_controls(harness, frame):
    """The private controls use only the named token and one frame bound."""
    scratch = tempfile.mkdtemp(prefix="ovadrive-replay-input-controls-")
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    try:
        stub = os.path.join(scratch, "record-driver.py")
        with open(stub, "w", encoding="utf-8") as handle:
            handle.write(INPUT_RECORD_STUB)
        os.chmod(stub, 0o755)
        record = os.path.join(scratch, "input-record")
        disc_dir = os.path.join(scratch, "disc")
        os.makedirs(disc_dir)
        with open(os.path.join(disc_dir, "disc.bin"), "wb") as handle:
            handle.write(b"\0" * (2352 * 2))
        cue = os.path.join(disc_dir, "disc.cue")
        with open(cue, "w", encoding="utf-8") as handle:
            handle.write('FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n'
                         '    INDEX 01 00:00:00\n')
        bios = os.path.join(scratch, "bios.bin")
        with open(bios, "wb") as handle:
            handle.write(b"\0" * (1024 * 1024))
        os.makedirs(base, mode=0o700, exist_ok=True)
        floor = write_floor(base, "controls-floor.json", "refused",
                            "not-attempted", "none", "admission-refused")
        authority_dir = os.path.join(repo_root(), ".local", "authority")
        os.makedirs(authority_dir, mode=0o700, exist_ok=True)
        authority = os.path.join(
            authority_dir,
            "v0.6-replay-%s-%d-controls.md" % (harness.MILESTONE_DATE,
                                               os.getpid()))
        with open(cue, "rb") as handle:
            cue_sha = hashlib.sha256(handle.read()).hexdigest()
        with open(authority, "w", encoding="utf-8") as handle:
            handle.write("date=%s\ncue=%s\ncue-sha256=%s\n"
                         "input=up\ninput-scope=one-named-input-at-fixed-frame\n"
                         "input-date=%s\n"
                         % (harness.MILESTONE_DATE, cue, cue_sha,
                            harness.MILESTONE_DATE))
        os.chmod(authority, 0o600)
        env = os.environ.copy()
        env["STUB_INPUT_RECORD"] = record
        try:
            proc = run_harness([
                "--driver", stub, "--disc", cue, "--bios", bios, "--private",
                "--authority", authority, "--input", "up",
                "--input-frame", str(frame), "--input-cases", "--ledger",
                os.path.join(base, "controls.jsonl"), "--floor", floor,
                "--state-dir", os.path.join(base, "controls-state"),
            ], env=env)
        finally:
            try:
                os.remove(authority)
            except OSError:
                pass
        if proc.returncode != 0:
            sys.stderr.write(proc.stderr)
            return fail("replay-input-controls: the cases failed")
        try:
            with open(record, encoding="utf-8") as handle:
                lines = [line.split() for line in handle if line.strip()]
        except OSError:
            return fail("replay-input-controls: no recorded argv")
        tokens = []
        input_frames = set()
        no_input_frames = set()
        for argv in lines:
            if "--input" in argv:
                tokens.append(argv[argv.index("--input") + 1].split("@")[0])
                input_frames.add(argv[argv.index("--frames") + 1])
            else:
                no_input_frames.add(argv[argv.index("--frames") + 1])
        if tokens != ["up", "up"]:
            return fail("replay-input-controls: tokens %r" % tokens)
        if not input_frames or input_frames != no_input_frames:
            return fail("replay-input-controls: frame bounds %r %r"
                        % (sorted(input_frames), sorted(no_input_frames)))
        print("pass replay-input-controls")
        return 0
    finally:
        shutil.rmtree(scratch, ignore_errors=True)
        shutil.rmtree(base, ignore_errors=True)


def run_input(args, harness):
    """The authored input fixture and its three controls plus the gate."""
    if not args.driver:
        return fail("replay-input-flip: --driver required")
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    try:
        os.makedirs(base, mode=0o700, exist_ok=True)
        container = os.path.join(base, "input-fixture.ovb")
        with open(container, "wb") as handle:
            handle.write(_build_input_container(harness.PAD_MASKS["up"]))
        os.chmod(container, 0o600)
        frame = args.input_frame or INPUT_FRAME_DEFAULT
        status = 0
        status |= check_input_flip(harness, args, container, frame)
        status |= check_input_config(harness, frame)
        status |= check_input_no_input(harness, args, container, frame)
        status |= check_input_different(harness, args, container, frame)
        status |= check_input_authority(harness, args, frame)
        status |= check_input_controls(harness, frame)
        return status
    finally:
        shutil.rmtree(base, ignore_errors=True)


def check_screen_nonreached(harness, base, scratch):
    """A non-reached run whose frame looks like a screen appends nothing."""
    stub = os.path.join(scratch, "nonreached-screen-driver.py")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(NONREACHED_SCREEN_STUB)
    os.chmod(stub, 0o755)
    disc_dir = os.path.join(scratch, "nonreached-disc")
    os.makedirs(disc_dir)
    with open(os.path.join(disc_dir, "disc.bin"), "wb") as handle:
        handle.write(b"\0" * (2352 * 2))
    cue = os.path.join(disc_dir, "disc.cue")
    with open(cue, "w", encoding="utf-8") as handle:
        handle.write('FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n'
                     '    INDEX 01 00:00:00\n')
    bios = os.path.join(scratch, "nonreached-bios.bin")
    with open(bios, "wb") as handle:
        handle.write(b"\0" * (1024 * 1024))
    predicate = write_predicate(base, "predicate-nonreached.json", 2, 2)
    floor = write_floor(base, "nonreached-floor.json", "refused",
                        "not-attempted", "none", "admission-refused")
    authority_dir = os.path.join(repo_root(), ".local", "authority")
    os.makedirs(authority_dir, mode=0o700, exist_ok=True)
    authority = os.path.join(
        authority_dir,
        "v0.6-replay-%s-%d-nonreached.md" % (harness.MILESTONE_DATE,
                                             os.getpid()))
    with open(cue, "rb") as handle:
        cue_sha = hashlib.sha256(handle.read()).hexdigest()
    with open(authority, "w", encoding="utf-8") as handle:
        handle.write("date=%s\ncue=%s\ncue-sha256=%s\n"
                     % (harness.MILESTONE_DATE, cue, cue_sha))
    os.chmod(authority, 0o600)
    ledger = os.path.join(base, "nonreached.jsonl")
    state = os.path.join(base, "nonreached-state")
    try:
        proc = run_harness([
            "--driver", stub, "--disc", cue, "--bios", bios, "--private",
            "--authority", authority, "--screen", "--runs", "2",
            "--predicate", predicate, "--ledger", ledger,
            "--floor", floor, "--state-dir", state,
        ])
        rows = harness.read_ledger(ledger)
        if proc.returncode == 0:
            return fail("replay-screen-nonreached: a non-reached screen passed")
        if "reason=game-screen-without-reached" not in proc.stderr:
            return fail("replay-screen-nonreached: %r" % proc.stderr)
        if rows:
            return fail("replay-screen-nonreached: a row was appended")
    finally:
        try:
            os.remove(authority)
        except OSError:
            pass
    print("pass replay-screen-nonreached")
    return 0


def run_screen(args, harness):
    """The predicate, provenance and two-run screen cases."""
    if not args.driver or not args.ovb:
        return fail("replay-predicate-true: --driver and --ovb required")
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    scratch = tempfile.mkdtemp(prefix="ovadrive-replay-screen-")
    try:
        os.makedirs(base, mode=0o700, exist_ok=True)
        status = 0
        status |= check_predicate_true(harness, args, base)
        status |= check_predicate_false(harness, args, base)
        status |= check_predicate_provenance(harness, args, base)
        status |= check_screen_runs(harness, args, base, scratch)
        status |= check_screen_nonreached(harness, base, scratch)
        return status
    finally:
        shutil.rmtree(base, ignore_errors=True)
        shutil.rmtree(scratch, ignore_errors=True)


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--tracer", action="store_true")
    parser.add_argument("--bounds", action="store_true")
    parser.add_argument("--schema", action="store_true")
    parser.add_argument("--classifier", action="store_true")
    parser.add_argument("--ledger", action="store_true")
    parser.add_argument("--runs", action="store_true")
    parser.add_argument("--screen", action="store_true")
    parser.add_argument("--input", action="store_true")
    parser.add_argument("--input-frame", type=int, default=0)
    parser.add_argument("--driver")
    parser.add_argument("--ovb")
    parser.add_argument("--json-out")
    args = parser.parse_args(argv)

    harness = load_harness()
    status = 0
    # The default witness (no mode flag) is the tracer.
    default_tracer = (args.ovb and args.driver and not args.bounds
                      and not args.schema and not args.classifier
                      and not args.ledger and not args.runs and not args.screen
                      and not args.input)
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
    if args.ledger:
        status |= run_ledger(args, harness)
    if args.runs:
        status |= run_runs(args, harness)
    if args.screen:
        status |= run_screen(args, harness)
    if args.input:
        status |= run_input(args, harness)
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
        "predicate_schema": harness.PREDICATE_SCHEMA,
        "predicate_keys": ",".join(harness.PREDICATE_KEYS),
        "predicate_fields": ",".join(harness.PREDICATE_FIELDS),
        "baseline": "|".join(harness.BASELINES),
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
        # A reached run with no composed frame is a driver inconsistency.
        (data_read_evidence(),
         "reached-without-frame"),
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


def check_game_screen_predicate(harness):
    """A game-screen claim needs the registered predicate and the provenance."""
    # Without the predicate evidence a game-screen claim is refused.
    try:
        harness.classify(data_read_evidence(game_screen=1, ram_entered=1,
                                            ram_returned=1, frames=2,
                                            frame_nonuniform=1))
    except harness.ReplayError as error:
        if error.reason != "game-screen-predicate-absent":
            return fail("replay-classifier-game-screen-predicate: %r"
                        % error.reason)
    else:
        return fail("replay-classifier-game-screen-predicate: accepted no "
                    "predicate")
    # With the predicate, the stable window and the provenance it is a screen.
    accepted = harness.classify(data_read_evidence(
        ram_entered=1, ram_returned=1, frames=2, frame_nonuniform=1,
        game_screen=1, predicate_met=1, predicate_stable=1,
        predicate_frame=2, boot_before_predicate=1))
    if accepted != expected_row("data-read", "returned", "game-screen", "none",
                                "none", "1-99", "0"):
        return fail("replay-classifier-game-screen-predicate: %r" % accepted)
    # Each missing predicate or provenance bit is refused.
    missing = [
        {"predicate_stable": 0},
        {"boot_before_predicate": 0},
        {"predicate_met": 0},
    ]
    for override in missing:
        evidence = data_read_evidence(
            ram_entered=1, ram_returned=1, frames=2, frame_nonuniform=1,
            game_screen=1, predicate_met=1, predicate_stable=1,
            predicate_frame=2, boot_before_predicate=1)
        evidence.update(override)
        try:
            harness.classify(evidence)
        except harness.ReplayError as error:
            if error.reason != "game-screen-without-provenance":
                return fail("replay-classifier-game-screen-predicate: %r"
                            % error.reason)
        else:
            return fail("replay-classifier-game-screen-predicate: accepted %r"
                        % override)
    # A uniform backdrop can never be a game screen.
    try:
        harness.classify(data_read_evidence(
            ram_entered=1, ram_returned=1, frames=2, frame_nonuniform=0,
            game_screen=1, predicate_met=1, predicate_stable=1,
            predicate_frame=2, boot_before_predicate=1))
    except harness.ReplayError as error:
        if error.reason != "driver-protocol":
            return fail("replay-classifier-game-screen-predicate: %r"
                        % error.reason)
    else:
        return fail("replay-classifier-game-screen-predicate: accepted a "
                    "uniform backdrop")
    print("pass replay-classifier-game-screen-predicate")
    return 0


def baseline_evidence(**overrides):
    """A complete baseline evidence dict with the given overrides."""
    evidence = {
        "admitted": 1,
        "data_read": 0,
        "ram_entered": 0,
        "ram_returned": 0,
        "frames": 2,
        "frame_nonuniform": 0,
        "drive_sectors": 0,
        "outcome": "reached",
        "baseline": "no-disc",
        "predicate_met": 0,
        "predicate_stable": 0,
        "predicate_frame": 2,
        "boot_before_predicate": 0,
    }
    evidence.update(overrides)
    return evidence


def check_baseline_refusals(harness):
    """A baseline that meets the predicate or reads data is refused."""
    # A baseline that meets the predicate defeats the screen claim.
    try:
        harness.classify_baseline(baseline_evidence(predicate_met=1))
    except harness.ReplayError as error:
        if error.reason != "baseline-predicate-true":
            return fail("replay-baseline-true: %r" % error.reason)
    else:
        return fail("replay-baseline-true: accepted a true baseline")
    print("pass replay-baseline-true")
    # A data-read-failed baseline that read disc data is not a control.
    try:
        harness.classify_baseline(baseline_evidence(
            baseline="data-read-failed", data_read=1))
    except harness.ReplayError as error:
        if error.reason != "baseline-mismatch":
            return fail("replay-baseline-mismatch: %r" % error.reason)
    else:
        return fail("replay-baseline-mismatch: accepted a readable baseline")
    print("pass replay-baseline-mismatch")
    # A complete false baseline is accepted and keeps its private frame.
    result = harness.classify_baseline(baseline_evidence())
    if result["predicate_met"] != 0 or result["predicate_frame"] != 2:
        return fail("replay-baseline-false: %r" % result)
    print("pass replay-baseline-false")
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
        # frame-not-composed stays a pinned enum value but is unreachable now:
        # a reached run must have a frame, and a zero-frame budget or guest stop
        # maps to its own blocker first.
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


def check_renderer_blocker(harness):
    """A VDC or RAINBOW renderer blocker needs a data-read backdrop frame."""
    positive = [
        (data_read_evidence(ram_entered=1, frames=1, renderer="vdc"),
         "renderer-vdc"),
        (data_read_evidence(ram_entered=1, frames=1, renderer="rainbow"),
         "renderer-rainbow"),
        # king-bg0 and none name a composed renderer and change no blocker.
        (data_read_evidence(ram_entered=1, frames=1, renderer="king-bg0"),
         "bios-menu-not-reached"),
        (data_read_evidence(ram_entered=1, frames=1, renderer="none"),
         "bios-menu-not-reached"),
    ]
    for evidence, blocker in positive:
        row = harness.classify(evidence)
        if row["frame"] != "backdrop":
            return fail("replay-classifier-renderer-blocker: frame %r"
                        % row["frame"])
        if row["blocker"] != blocker:
            return fail("replay-classifier-renderer-blocker: %r != %r"
                        % (row["blocker"], blocker))
    refused = [
        # A renderer token without a data read cannot be derived.
        ({"admitted": 1, "data_read": 0, "renderer": "vdc"},
         "driver-protocol"),
        ({"admitted": 0, "data_read": 0, "renderer": "rainbow"},
         "driver-protocol"),
        # A renderer blocker needs the composed backdrop frame.
        (data_read_evidence(ram_entered=1, frames=1, frame_nonuniform=1,
                            renderer="vdc"),
         "driver-protocol"),
        # An unknown renderer value is never trusted.
        (data_read_evidence(ram_entered=1, frames=1, renderer="unknown"),
         "driver-protocol"),
    ]
    for evidence, reason in refused:
        try:
            harness.classify(evidence)
        except harness.ReplayError as error:
            if error.reason != reason:
                return fail("replay-classifier-renderer-blocker: %r != %r"
                            % (error.reason, reason))
        else:
            return fail("replay-classifier-renderer-blocker: accepted %r"
                        % evidence)
    print("pass replay-classifier-renderer-blocker")
    return 0


def check_game_screen_without_reached(harness):
    """A game-screen-looking frame on a non-reached run is never a claim."""
    for outcome, fault in (("budget-exhausted", None),
                           ("guest-stop", "unsupported-opcode")):
        evidence = data_read_evidence(
            ram_entered=1, ram_returned=1, frames=2, frame_nonuniform=1,
            game_screen=1, predicate_met=1, predicate_stable=1,
            predicate_frame=2, boot_before_predicate=1, outcome=outcome)
        if fault is not None:
            evidence["fault"] = fault
        try:
            harness.classify(evidence)
        except harness.ReplayError as error:
            if error.reason != "game-screen-without-reached":
                return fail("replay-classifier-game-screen-without-reached: %r"
                            % error.reason)
        else:
            return fail("replay-classifier-game-screen-without-reached: "
                        "accepted a non-reached screen")
    print("pass replay-classifier-game-screen-without-reached")
    return 0


def check_renderer_frame_alignment(harness):
    """The driver's renderer token uses the same any-frame flag as the axis."""
    source = os.path.join(repo_root(), "tools", "replay-driver.c")
    with open(source, encoding="utf-8") as handle:
        text = handle.read()
    marker = "renderer_name(&machine->video_observation,"
    index = text.find(marker)
    if index < 0:
        return fail("replay-driver-renderer-frame: no renderer_name call")
    call = text[index:].split(")", 1)[0]
    if "frame_nonuniform" not in call or "last_nonuniform" in call:
        return fail("replay-driver-renderer-frame: renderer uses the last frame")
    print("pass replay-driver-renderer-frame")
    return 0


def run_classifier(args, harness):
    status = 0
    status |= check_closed_axes(harness)
    status |= check_inconsistent(harness)
    status |= check_game_screen_predicate(harness)
    status |= check_baseline_refusals(harness)
    status |= check_blocker_precedence(harness)
    status |= check_renderer_blocker(harness)
    status |= check_game_screen_without_reached(harness)
    status |= check_renderer_frame_alignment(harness)
    return status


def ledger_row(admission, boot, frame, stop="screen-not-reached",
               blocker="boot-not-entered", frames="0", sectors="0"):
    """One schema-valid ledger row for the synthetic cases."""
    return {
        "schema": "ovadrive-replay/1",
        "admission": admission,
        "boot": boot,
        "frame": frame,
        "stop": stop,
        "blocker": blocker,
        "counts": {"frames": frames, "sectors": sectors},
    }


def write_floor(base, name, admission, boot, frame, blocker):
    """Write a temporary floor under .local/replay/test-<pid>/."""
    path = os.path.join(base, name)
    with open(path, "w", encoding="utf-8") as handle:
        json.dump({
            "schema": "ovadrive-rung-floor/1",
            "admission": admission,
            "boot": boot,
            "frame": frame,
            "blocker": blocker,
        }, handle)
    return path


def write_ledger(base, name, rows):
    """Write a temporary JSONL ledger under .local/replay/test-<pid>/."""
    path = os.path.join(base, name)
    with open(path, "w", encoding="utf-8") as handle:
        for row in rows:
            handle.write(json.dumps(row, sort_keys=True) + "\n")
    return path


def check_ledger_advance(harness, base):
    """A run above the floor advances the claim and is not a regression."""
    floor = harness.read_floor(write_floor(
        base, "advance-floor.json", "cue-admitted", "not-attempted", "none",
        "data-read-failed"))
    row = ledger_row("data-read", "attempted", "none")
    rows = harness.read_ledger(write_ledger(base, "advance.jsonl", [row]))
    claim = harness.claim_over(floor, rows)
    if claim["admission"] != "data-read" or claim["boot"] != "attempted":
        return fail("replay-ledger-advance: the claim did not advance")
    if claim["blocker"] != "boot-not-entered":
        return fail("replay-ledger-advance: wrong blocker")
    try:
        harness.check_regression(floor, [], row)
    except harness.ReplayError as error:
        return fail("replay-ledger-advance: %r" % error.reason)
    print("pass replay-ledger-advance")
    return 0


def check_ledger_hold(harness, base):
    """A run equal to the floor holds the claim and passes."""
    floor = harness.read_floor(write_floor(
        base, "hold-floor.json", "data-read", "attempted", "none",
        "boot-not-entered"))
    row = ledger_row("data-read", "attempted", "none")
    rows = harness.read_ledger(write_ledger(base, "hold.jsonl", [row]))
    claim = harness.claim_over(floor, rows)
    expected = {"admission": "data-read", "boot": "attempted", "frame": "none",
                "blocker": "boot-not-entered"}
    if claim != expected:
        return fail("replay-ledger-hold: the claim changed")
    try:
        harness.check_regression(floor, rows, row)
    except harness.ReplayError as error:
        return fail("replay-ledger-hold: %r" % error.reason)
    print("pass replay-ledger-hold")
    return 0


def check_ledger_regression(harness, base):
    """A run below the floor fails rung-regressed."""
    floor = harness.read_floor(write_floor(
        base, "regression-floor.json", "data-read", "entered", "none",
        "frame-not-composed"))
    row = ledger_row("data-read", "attempted", "none")
    try:
        harness.check_regression(floor, [], row)
    except harness.ReplayError as error:
        if error.reason != "rung-regressed":
            return fail("replay-ledger-regression: %r" % error.reason)
    else:
        return fail("replay-ledger-regression: accepted a regression")
    print("pass replay-ledger-regression")
    return 0


def check_ledger_malformed(harness, base):
    """A malformed row fails the ledger and a malformed floor is refused."""
    bad_rows = [
        dict(ledger_row("data-read", "attempted", "none"),
             admission="accepted"),
        dict(ledger_row("data-read", "attempted", "none"), extra="x"),
        dict(ledger_row("data-read", "attempted", "none"),
             counts={"frames": 5, "sectors": "0"}),
    ]
    for index, bad in enumerate(bad_rows):
        path = write_ledger(base, "malformed-%d.jsonl" % index, [bad])
        try:
            harness.read_ledger(path)
        except harness.ReplayError as error:
            if error.reason != "ledger-malformed":
                return fail("replay-ledger-malformed: %r" % error.reason)
        else:
            return fail("replay-ledger-malformed: accepted a bad row")
    bad_floor = os.path.join(base, "malformed-floor.json")
    with open(bad_floor, "w", encoding="utf-8") as handle:
        json.dump({
            "schema": "ovadrive-rung-floor/1",
            "admission": "data-read",
            "boot": "attempted",
            "frame": "none",
            "blocker": "boot-not-entered",
            "counts": "0",
        }, handle)
    try:
        harness.read_floor(bad_floor)
    except harness.ReplayError as error:
        if error.reason != "floor-malformed":
            return fail("replay-ledger-malformed: %r" % error.reason)
    else:
        return fail("replay-ledger-malformed: accepted a bad floor")
    print("pass replay-ledger-malformed")
    return 0


def check_ledger_deleted_max(harness, base):
    """Deleting the highest row cannot lower the claim below the floor."""
    floor = harness.read_floor(write_floor(
        base, "deleted-floor.json", "data-read", "entered", "none",
        "frame-not-composed"))
    high = ledger_row("data-read", "entered", "bios-menu",
                      blocker="screen-predicate-absent")
    low = ledger_row("data-read", "attempted", "none")
    path = write_ledger(base, "deleted.jsonl", [high, low])
    before = harness.claim_over(floor, harness.read_ledger(path))
    if before["frame"] != "bios-menu" or before["boot"] != "entered":
        return fail("replay-ledger-deleted-max: the high row was not claimed")
    # Delete the highest row: only the low row remains.
    write_ledger(base, "deleted.jsonl", [low])
    after = harness.claim_over(floor, harness.read_ledger(path))
    expected = {"admission": "data-read", "boot": "entered", "frame": "none",
                "blocker": "frame-not-composed"}
    if after != expected:
        return fail("replay-ledger-deleted-max: the claim lowered")
    # A run below the floor still fails after the deletion.
    try:
        harness.check_regression(floor, harness.read_ledger(path), low)
    except harness.ReplayError as error:
        if error.reason != "rung-regressed":
            return fail("replay-ledger-deleted-max: %r" % error.reason)
    else:
        return fail("replay-ledger-deleted-max: accepted a below-floor run")
    print("pass replay-ledger-deleted-max")
    return 0


def run_ledger(args, harness):
    """The five synthetic ledger cases under .local/replay/test-<pid>/."""
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    try:
        os.makedirs(base, mode=0o700, exist_ok=True)
        status = 0
        status |= check_ledger_advance(harness, base)
        status |= check_ledger_hold(harness, base)
        status |= check_ledger_regression(harness, base)
        status |= check_ledger_malformed(harness, base)
        status |= check_ledger_deleted_max(harness, base)
        return status
    finally:
        shutil.rmtree(base, ignore_errors=True)


def harness_path():
    return os.path.join(repo_root(), "tools", "staged_replay.py")


def run_harness(argv, env=None, timeout=120):
    """Run the harness CLI as its own process with captured output."""
    return subprocess.run(
        [sys.executable, harness_path()] + argv,
        capture_output=True, text=True, timeout=timeout, env=env)


def check_runs_agree(harness, args, base):
    """Two runs on the authored container agree and append two rows."""
    floor = write_floor(base, "runs-floor.json", "refused", "not-attempted",
                        "none", "admission-refused")
    ledger = os.path.join(base, "runs-agree.jsonl")
    state = os.path.join(base, "runs-agree-state")
    proc = run_harness([
        "--driver", args.driver, "--ovb", args.ovb, "--runs", "2",
        "--frames", "1", "--ledger", ledger, "--floor", floor,
        "--state-dir", state,
    ])
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        return fail("replay-runs-agree: harness exited %d" % proc.returncode)
    rows = harness.read_ledger(ledger)
    if len(rows) != 2:
        return fail("replay-runs-agree: %d rows" % len(rows))
    axes = ("admission", "boot", "frame", "stop", "blocker")
    if any(rows[0][axis] != rows[1][axis] for axis in axes):
        return fail("replay-runs-agree: the two rows disagree")
    lines = [line for line in proc.stdout.splitlines() if line.strip()]
    if len(lines) != 1:
        return fail("replay-runs-agree: %d lines" % len(lines))
    print("pass replay-runs-agree")
    return 0


def check_runs_disagree(harness, args, base, scratch):
    """A second invocation with different evidence appends no row."""
    stub = os.path.join(scratch, "disagree-driver.py")
    counter = os.path.join(scratch, "disagree-counter")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(DISAGREE_STUB)
    os.chmod(stub, 0o755)
    floor = write_floor(base, "disagree-floor.json", "refused",
                        "not-attempted", "none", "admission-refused")
    ledger = os.path.join(base, "runs-disagree.jsonl")
    state = os.path.join(base, "runs-disagree-state")
    env = os.environ.copy()
    env["STUB_COUNTER"] = counter
    proc = run_harness([
        "--driver", stub, "--ovb", args.ovb, "--runs", "2", "--frames", "1",
        "--ledger", ledger, "--floor", floor, "--state-dir", state,
    ], env=env)
    if proc.returncode != 2 or \
            "reason=two-run-disagreement" not in proc.stderr:
        return fail("replay-runs-disagree: %d %r"
                    % (proc.returncode, proc.stderr))
    if os.path.exists(ledger) and os.path.getsize(ledger) != 0:
        return fail("replay-runs-disagree: a row was appended")
    print("pass replay-runs-disagree")
    return 0


def check_cli_real_path(harness, args, base, scratch):
    """The --disc --bios path passes the staged cue and the BIOS to the driver."""
    stub = os.path.join(scratch, "record-driver.py")
    argv_out = os.path.join(scratch, "recorded-argv")
    with open(stub, "w", encoding="utf-8") as handle:
        handle.write(RECORD_STUB)
    os.chmod(stub, 0o755)
    disc_dir = os.path.join(scratch, "disc")
    os.makedirs(disc_dir)
    with open(os.path.join(disc_dir, "disc.bin"), "wb") as handle:
        handle.write(b"\0" * (2352 * 2))
    cue = os.path.join(disc_dir, "disc.cue")
    with open(cue, "w", encoding="utf-8") as handle:
        handle.write('FILE "disc.bin" BINARY\n  TRACK 01 MODE1/2352\n'
                     '    INDEX 01 00:00:00\n')
    bios = os.path.join(scratch, "bios.bin")
    with open(bios, "wb") as handle:
        handle.write(b"\0" * (1024 * 1024))
    authority_dir = os.path.join(repo_root(), ".local", "authority")
    os.makedirs(authority_dir, mode=0o700, exist_ok=True)
    authority = os.path.join(
        authority_dir,
        "v0.6-replay-%s-%d.md" % (harness.MILESTONE_DATE, os.getpid()))
    with open(cue, "rb") as handle:
        cue_sha = hashlib.sha256(handle.read()).hexdigest()
    with open(authority, "w", encoding="utf-8") as handle:
        handle.write("date=%s\ncue=%s\ncue-sha256=%s\n"
                     % (harness.MILESTONE_DATE, cue, cue_sha))
    os.chmod(authority, 0o600)
    floor = write_floor(base, "real-floor.json", "refused", "not-attempted",
                        "none", "admission-refused")
    ledger = os.path.join(base, "real-path.jsonl")
    state = os.path.join(base, "real-path-state")
    env = os.environ.copy()
    env["CI"] = "1"
    env["STUB_ARGV"] = argv_out
    try:
        proc = run_harness([
            "--driver", stub, "--disc", cue, "--bios", bios, "--private",
            "--authority", authority, "--runs", "1", "--frames", "1",
            "--ledger", ledger, "--floor", floor, "--state-dir", state,
        ], env=env)
    finally:
        try:
            os.remove(authority)
        except OSError:
            pass
    if proc.returncode != 0:
        sys.stderr.write(proc.stderr)
        return fail("replay-cli-real-path: harness exited %d"
                    % proc.returncode)
    try:
        with open(argv_out, encoding="utf-8") as handle:
            recorded = handle.read().splitlines()
    except OSError:
        return fail("replay-cli-real-path: no recorded argv")
    if "--bios" not in recorded or bios not in recorded:
        return fail("replay-cli-real-path: --bios was not passed")
    if "--replay" not in recorded:
        return fail("replay-cli-real-path: --replay was not passed")
    media = recorded[recorded.index("--replay") + 1]
    if not media.endswith("disc.cue") or "/.local/" not in media:
        return fail("replay-cli-real-path: the cue was not staged under .local")
    if bios in proc.stdout or disc_dir in proc.stdout:
        return fail("replay-cli-real-path: the harness echoed a path")
    if len([line for line in proc.stdout.splitlines() if line.strip()]) != 1:
        return fail("replay-cli-real-path: not one JSON line")
    print("pass replay-cli-real-path")
    return 0


def check_budget_exhausted(harness, args):
    """An attempt-budget run reports budget-exhausted, exits 4, and is a stop."""
    proc = subprocess.run(
        [args.driver, "--replay", args.ovb, "1", "120000",
         "--frames", "1", "--ovb"],
        capture_output=True, text=True)
    if proc.returncode != 4:
        return fail("replay-budget-exhausted: exit %d" % proc.returncode)
    if "outcome=budget-exhausted" not in proc.stdout:
        return fail("replay-budget-exhausted: outcome")
    row = harness.classify(harness.parse_evidence(proc.stdout.encode()))
    if row["stop"] != "deadline" or row["blocker"] != "deadline":
        return fail("replay-budget-exhausted: %r" % row)
    print("pass replay-budget-exhausted")
    return 0


def run_runs(args, harness):
    """The two-run agreement/disagreement and real-path CLI cases."""
    if not args.driver or not args.ovb:
        return fail("replay-runs-agree: --driver and --ovb required")
    base = os.path.join(repo_root(), ".local", "replay",
                        "test-%d" % os.getpid())
    scratch = tempfile.mkdtemp(prefix="ovadrive-replay-runs-")
    try:
        os.makedirs(base, mode=0o700, exist_ok=True)
        status = 0
        status |= check_runs_agree(harness, args, base)
        status |= check_runs_disagree(harness, args, base, scratch)
        status |= check_budget_exhausted(harness, args)
        status |= check_cli_real_path(harness, args, base, scratch)
        return status
    finally:
        shutil.rmtree(base, ignore_errors=True)
        shutil.rmtree(scratch, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
