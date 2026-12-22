#!/usr/bin/env python3
"""Bounded staged replay harness (Phase 22, REPLAY-01).

It stages the run's input under ``<state-dir>/staged/<run-id>/``, runs the
bounded C evidence driver in its own process group, parses the one path-free
evidence line into a dict, derives the closed axes with :func:`classify` and
prints exactly one JSON line from the fixed schema.

Python 3 standard library only. The harness never prints the driver's raw
streams, a path, a title, a serial, a digest, a volume label, a raw PC, an
address or an exact count; the JSON line carries closed enum values and
bucketed counts only.

The deadline chain is driver budget (<= 120000 ms) < driver watchdog (130 s) <
harness deadline (default 150000 ms). The harness refuses a production
``--deadline-ms`` at or below 130000 ms, reads stdout with a 64 KiB bound and
kills the whole child process group on a deadline or an overflow.
"""

import argparse
import errno
import hashlib
import json
import os
import select
import shutil
import signal
import stat
import subprocess
import sys
import time

SCHEMA = "ovadrive-replay/1"

# The deadline chain. These must match tests/replay-schema.txt and the driver.
DEFAULT_DEADLINE_MS = 150000
STDOUT_LIMIT = 65536
MIN_PRODUCTION_DEADLINE_MS = 130000  # a production deadline must exceed this

# The current milestone date the authority record must carry.
MILESTONE_DATE = "2026-12-21"

# The closed enums (must match tests/replay-schema.txt exactly).
ADMISSION = ["refused", "cue-admitted", "data-read"]
BOOT = ["not-attempted", "attempted", "entered", "returned"]
FRAME = ["none", "backdrop", "bios-menu", "game-screen"]
STOP = [
    "none",
    "deadline",
    "guest-fault",
    "drive-refused",
    "kestrel-unimplemented",
    "vdc-unimplemented",
    "rainbow-unimplemented",
    "screen-not-reached",
]
BLOCKER = [
    "none",
    "admission-refused",
    "data-read-failed",
    "boot-not-entered",
    "frame-not-composed",
    "bios-menu-not-reached",
    "deadline",
    "guest-fault",
    "drive-refused",
    "kestrel-unimplemented",
    "vdc-unimplemented",
    "rainbow-unimplemented",
    "screen-predicate-absent",
    "renderer-vdc",
    "renderer-rainbow",
]
BUCKETS = ["0", "1-99", "100-999", "1000-9999", "10000+"]

# The renderer capability evidence the pre-flight records. ``vdc`` and
# ``rainbow`` name a layer the guest enabled that the renderer cannot compose;
# ``king-bg0`` and ``none`` change no blocker.
RENDERERS = ["king-bg0", "vdc", "rainbow", "none"]
RENDERER_BLOCKERS = {"vdc": "renderer-vdc", "rainbow": "renderer-rainbow"}

KEYS = ["schema", "admission", "boot", "frame", "stop", "blocker", "counts"]
COUNTS_KEYS = ["frames", "sectors"]

# The pre-registered screen predicate config: a private file with exactly these
# keys, a fixed schema token and two positive integers. The values never enter
# a tracked file and are never printed.
PREDICATE_SCHEMA = "ovadrive-screen-predicate/1"
PREDICATE_KEYS = ["schema", "frame-min", "stable-min"]
PREDICATE_FIELDS = ["predicate_met", "predicate_stable", "predicate_frame",
                    "boot_before_predicate"]
BASELINES = ["no-disc", "data-read-failed"]

# The tracked floor's schema and keys (tests/rung-floor.json).
FLOOR_SCHEMA = "ovadrive-rung-floor/1"
FLOOR_KEYS = ["schema", "admission", "boot", "frame", "blocker"]
RANKED_AXES = [("admission", ADMISSION), ("boot", BOOT), ("frame", FRAME)]

# Every evidence key the driver may emit. An unknown key is a protocol error.
ALLOWED_KEYS = frozenset([
    "admitted", "data_read", "magic_match", "start_nonzero", "count_in_range",
    "sectors_bucket", "refusal", "ram_entered", "ram_returned", "frames",
    "frame_nonuniform", "drive_sectors", "outcome", "attempts", "fault", "pc",
    "opcode", "register", "drive-command", "atn", "game_screen", "renderer",
    "layers", "baseline", "predicate_met", "predicate_stable",
    "predicate_frame", "boot_before_predicate", "input_flip", "input_before",
    "input_after", "input_button", "input_frame",
])
INT_KEYS = frozenset([
    "admitted", "data_read", "magic_match", "start_nonzero", "count_in_range",
    "ram_entered", "ram_returned", "frames", "frame_nonuniform", "drive_sectors",
    "attempts", "game_screen", "predicate_met", "predicate_stable",
    "predicate_frame", "boot_before_predicate", "input_flip", "input_before",
    "input_after", "input_frame",
])

# The closed pad token set and the port-0 button bit each names. The driver
# owns the same table; a token outside it is a usage refusal.
PAD_TOKENS = ["up", "down", "left", "right", "i", "ii", "iii", "iv", "v",
              "vi", "run", "select"]
PAD_MASKS = {
    "up": 0x0001, "down": 0x0002, "left": 0x0004, "right": 0x0008,
    "i": 0x0800, "ii": 0x0400, "iii": 0x0200, "iv": 0x0040,
    "v": 0x0080, "vi": 0x0100, "run": 0x0020, "select": 0x0010,
}

# The driver's input stability window and the margin it composes after it. The
# harness computes the same effective frame bound for every input case, so a
# no-input control is never given fewer frames than an input run.
INPUT_STABILITY_FRAMES = 4
INPUT_AFTER_MARGIN = 2


def input_frame_bound(frame):
    """The effective completed-frame bound for a named-input run."""
    return frame + INPUT_STABILITY_FRAMES + INPUT_AFTER_MARGIN


class ReplayError(Exception):
    """A typed harness error. ``reason`` is the path-free token after reason=."""

    def __init__(self, reason):
        super().__init__(reason)
        self.reason = reason


def bucket(count):
    """Bucket a count with the disc-record boundaries."""
    if count == 0:
        return "0"
    if count < 100:
        return "1-99"
    if count < 1000:
        return "100-999"
    if count < 10000:
        return "1000-9999"
    return "10000+"


def _flag(evidence, key):
    """Read a 0/1 evidence flag; anything else is a protocol error."""
    value = evidence.get(key, 0)
    if value not in (0, 1):
        raise ReplayError("driver-protocol")
    return int(value)


def _count(evidence, key):
    """Read a non-negative integer evidence count; anything else is a protocol error."""
    value = evidence.get(key, 0)
    if isinstance(value, bool):
        raise ReplayError("driver-protocol")
    try:
        number = int(value)
    except (TypeError, ValueError):
        raise ReplayError("driver-protocol")
    if number < 0:
        raise ReplayError("driver-protocol")
    return number


def classify(evidence):
    """Derive the closed axes from the driver evidence dict.

    Every axis is derived from evidence, never from a self-reported rung. An
    unknown key (including ``rung``) is a protocol error, so a self-reported
    rung cannot become an axis. A boot or frame claim without a data read is
    refused as inconsistent; a game-screen claim is refused because the Phase
    23 predicate does not exist.
    """
    for key in evidence:
        if key not in ALLOWED_KEYS:
            raise ReplayError("driver-protocol")

    renderer = evidence.get("renderer")
    if renderer is not None and renderer not in RENDERERS:
        raise ReplayError("driver-protocol")
    # A baseline is classified by :func:`classify_baseline`; mixing it into a
    # screen row is a protocol error.
    if "baseline" in evidence:
        raise ReplayError("driver-protocol")

    admitted = _flag(evidence, "admitted")
    data_read = _flag(evidence, "data_read")
    ram_entered = _flag(evidence, "ram_entered")
    ram_returned = _flag(evidence, "ram_returned")
    frame_nonuniform = _flag(evidence, "frame_nonuniform")
    game_screen = _flag(evidence, "game_screen")
    frames = _count(evidence, "frames")
    sectors = _count(evidence, "drive_sectors")
    predicate_present = any(key in evidence for key in PREDICATE_FIELDS)
    predicate_met = _flag(evidence, "predicate_met")
    predicate_stable = _flag(evidence, "predicate_stable")
    boot_before_predicate = _flag(evidence, "boot_before_predicate")
    if "predicate_frame" in evidence:
        _count(evidence, "predicate_frame")

    # A renderer blocker is evidence from a completed composition: a token
    # without a data read cannot be derived and is a protocol error.
    if renderer in RENDERER_BLOCKERS and not data_read:
        raise ReplayError("driver-protocol")

    counts = {"frames": bucket(frames), "sectors": bucket(sectors)}
    row = {
        "schema": SCHEMA,
        "admission": "refused",
        "boot": "not-attempted",
        "frame": "none",
        "stop": "none",
        "blocker": "admission-refused",
        "counts": counts,
    }

    if not admitted:
        if ram_entered or ram_returned or frames > 0 or frame_nonuniform:
            raise ReplayError("inconsistent-boot-without-data-read")
        if game_screen:
            raise ReplayError("inconsistent-frame-without-data-read")
        return row

    if not data_read:
        row["admission"] = "cue-admitted"
        row["blocker"] = "data-read-failed"
        if ram_entered or ram_returned or frames > 0 or frame_nonuniform:
            raise ReplayError("inconsistent-boot-without-data-read")
        if game_screen:
            raise ReplayError("inconsistent-frame-without-data-read")
        return row

    row["admission"] = "data-read"
    if ram_returned and not ram_entered:
        raise ReplayError("inconsistent-return-without-entry")
    # A game-screen claim needs the registered predicate, the stable window and
    # the boot provenance, and only a composed (non-uniform) frame can be one.
    game_screen_accepted = False
    if game_screen:
        if not predicate_present:
            raise ReplayError("game-screen-predicate-absent")
        if not (predicate_met and predicate_stable and boot_before_predicate):
            raise ReplayError("game-screen-without-provenance")
        if not frame_nonuniform:
            raise ReplayError("driver-protocol")
        game_screen_accepted = True

    if ram_returned:
        row["boot"] = "returned"
    elif ram_entered:
        row["boot"] = "entered"
    else:
        row["boot"] = "attempted"

    if game_screen_accepted:
        row["frame"] = "game-screen"
    elif frames == 0:
        row["frame"] = "none"
    elif frame_nonuniform:
        row["frame"] = "bios-menu"
    else:
        row["frame"] = "backdrop"

    # A VDC or RAINBOW renderer blocker is only derivable from a composed
    # backdrop frame; any other frame makes the token a protocol error.
    if renderer in RENDERER_BLOCKERS and row["frame"] != "backdrop":
        raise ReplayError("driver-protocol")

    outcome = evidence.get("outcome")
    fault = evidence.get("fault")
    if outcome == "budget-exhausted":
        row["stop"] = "deadline"
    elif outcome == "guest-stop":
        if fault == "unmapped-io" and "drive-command" in evidence:
            row["stop"] = "drive-refused"
        elif fault == "unmapped-io" and "register" in evidence:
            row["stop"] = "kestrel-unimplemented"
        else:
            row["stop"] = "guest-fault"
    elif outcome == "reached":
        # A reached run must have composed at least one frame; a zero-frame
        # "reached" is a driver inconsistency, never a boot/frame claim.
        if frames == 0:
            raise ReplayError("reached-without-frame")
        row["stop"] = "none" if game_screen_accepted else "screen-not-reached"
    else:
        raise ReplayError("inconsistent-outcome")

    # A game-screen claim needs a reached run. A budget or guest stop that
    # happens to look like a screen is a driver inconsistency, never a claim.
    if game_screen_accepted and row["stop"] != "none":
        raise ReplayError("game-screen-without-reached")

    if game_screen_accepted:
        row["blocker"] = "none"
    elif row["stop"] == "deadline":
        row["blocker"] = "deadline"
    elif row["stop"] == "drive-refused":
        row["blocker"] = "drive-refused"
    elif row["stop"] == "kestrel-unimplemented":
        row["blocker"] = "kestrel-unimplemented"
    elif row["stop"] == "guest-fault":
        row["blocker"] = "guest-fault"
    elif renderer in RENDERER_BLOCKERS:
        # The guest enabled a layer the renderer cannot compose. A king-bg0 or
        # none renderer changes no blocker.
        row["blocker"] = RENDERER_BLOCKERS[renderer]
    elif row["boot"] == "attempted":
        row["blocker"] = "boot-not-entered"
    elif row["frame"] == "none":
        row["blocker"] = "frame-not-composed"
    elif row["frame"] == "backdrop":
        row["blocker"] = "bios-menu-not-reached"
    elif row["frame"] == "bios-menu":
        row["blocker"] = "screen-predicate-absent"
    else:
        row["blocker"] = "none"
    return row


def classify_baseline(evidence):
    """Classify a no-disc or data-read-failed baseline run.

    A baseline must carry its typed ``baseline`` token and the predicate fields,
    must report no disc data read (``data_read=0``) and must be
    ``predicate_met=0``: a baseline that meets the predicate defeats the screen
    claim, and a baseline that read disc data is not a control.
    """
    for key in evidence:
        if key not in ALLOWED_KEYS:
            raise ReplayError("driver-protocol")
    baseline = evidence.get("baseline")
    if baseline not in BASELINES:
        raise ReplayError("driver-protocol")
    for key in PREDICATE_FIELDS:
        if key not in evidence:
            raise ReplayError("driver-protocol")
    if _flag(evidence, "data_read"):
        raise ReplayError("baseline-mismatch")
    predicate_met = _flag(evidence, "predicate_met")
    predicate_stable = _flag(evidence, "predicate_stable")
    _flag(evidence, "boot_before_predicate")
    predicate_frame = _count(evidence, "predicate_frame")
    if predicate_met:
        raise ReplayError("baseline-predicate-true")
    return {
        "baseline": baseline,
        "predicate_met": 0,
        "predicate_stable": predicate_stable,
        "predicate_frame": predicate_frame,
    }


def _rank(enum, value):
    """The rank of a closed axis value under the pinned rank order."""
    return enum.index(value)


def _validate_row(row):
    """Validate one ledger row: exact keys, closed enums and bucket strings.

    An extra key, an unknown enum value, an exact integer count, a non-bucket
    count string or a path-like axis string fails the row. A malformed row is
    never skipped or repaired.
    """
    if not isinstance(row, dict) or set(row) != set(KEYS):
        raise ReplayError("ledger-malformed")
    if row["schema"] != SCHEMA:
        raise ReplayError("ledger-malformed")
    for axis, enum in RANKED_AXES:
        if row[axis] not in enum:
            raise ReplayError("ledger-malformed")
    if row["stop"] not in STOP or row["blocker"] not in BLOCKER:
        raise ReplayError("ledger-malformed")
    counts = row["counts"]
    if not isinstance(counts, dict) or set(counts) != set(COUNTS_KEYS):
        raise ReplayError("ledger-malformed")
    for value in counts.values():
        if not isinstance(value, str) or value not in BUCKETS:
            raise ReplayError("ledger-malformed")
    for key in ("admission", "boot", "frame", "stop", "blocker"):
        value = row[key]
        if not isinstance(value, str) or "/" in value or "\\" in value:
            raise ReplayError("ledger-malformed")


def claim_over(floor, rows):
    """The durable claim: the component-wise maximum of the floor and rows.

    The three ranked axes take their component-wise maximum under the pinned
    rank order. The blocker comes from the furthest entry: the floor when the
    floor is the maximum, otherwise the furthest ledger row.
    """
    entries = [floor] + list(rows)
    claim = {}
    for axis, enum in RANKED_AXES:
        claim[axis] = max(entries,
                          key=lambda entry: _rank(enum, entry[axis]))[axis]
    best = floor
    best_key = (_rank(FRAME, floor["frame"]), _rank(BOOT, floor["boot"]),
                _rank(ADMISSION, floor["admission"]))
    for row in rows:
        key = (_rank(FRAME, row["frame"]), _rank(BOOT, row["boot"]),
               _rank(ADMISSION, row["admission"]))
        if key > best_key:
            best = row
            best_key = key
    claim["blocker"] = best["blocker"]
    return claim


def check_regression(floor, rows, row):
    """Raise rung-regressed when a run is below the floor or the ledger maximum.

    The floor is tracked separately, so deleting the highest ledger row cannot
    lower the claim: a run below the floor still fails. The maximum of the floor
    and the ledger already covers the floor, so one check suffices.
    """
    for axis, enum in RANKED_AXES:
        highest = max([floor[axis]] + [entry[axis] for entry in rows],
                      key=lambda value: _rank(enum, value))
        if _rank(enum, row[axis]) < _rank(enum, highest):
            raise ReplayError("rung-regressed")


def parse_evidence(data):
    """Parse the driver's one key=value evidence line into a dict.

    Any unknown or missing key, a duplicate key, a token without ``=`` or more
    than one line is a typed ``driver-protocol`` error; the raw line is never
    echoed.
    """
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError:
        raise ReplayError("driver-protocol")
    line = text.strip()
    if "\n" in line:
        raise ReplayError("driver-protocol")
    evidence = {}
    for token in line.split():
        if "=" not in token:
            raise ReplayError("driver-protocol")
        key, value = token.split("=", 1)
        if key not in ALLOWED_KEYS or key in evidence:
            raise ReplayError("driver-protocol")
        evidence[key] = value
    for key in ("admitted", "data_read"):
        if key not in evidence:
            raise ReplayError("driver-protocol")
    for key in INT_KEYS & set(evidence):
        try:
            evidence[key] = int(evidence[key], 10)
        except ValueError:
            raise ReplayError("driver-protocol")
    if int(evidence["admitted"]):
        if evidence.get("data_read") and "outcome" in evidence:
            for key in ("frames", "drive_sectors", "attempts"):
                if key not in evidence:
                    raise ReplayError("driver-protocol")
    return evidence


def _kill_group(pid):
    """SIGKILL the process group whose id is ``pid`` (start_new_session).

    A missing group is ``ProcessLookupError``; on macOS a group whose only
    member is a reaped-to-be zombie leader reports ``EPERM``. Both mean there is
    nothing left to signal.
    """
    try:
        os.killpg(pid, signal.SIGKILL)
    except (ProcessLookupError, PermissionError):
        pass


def run_bounded_child(argv, deadline_ms, stdout_limit):
    """Run ``argv`` in its own process group with a deadline and stdout bound.

    Returns the captured stdout bytes on a clean exit. Raises
    :class:`ReplayError` with ``deadline`` or ``stdout-overflow`` and kills the
    whole process group on either; on a clean exit it also kills the group so a
    stray grandchild cannot survive.
    """
    proc = subprocess.Popen(
        argv,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        start_new_session=True,
    )
    # start_new_session makes the child a session and group leader: pgid == pid.
    pgid = proc.pid
    deadline = time.monotonic() + (deadline_ms / 1000.0)
    out = bytearray()
    open_fds = {proc.stdout.fileno(): "stdout", proc.stderr.fileno(): "stderr"}
    error = None
    try:
        while open_fds:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                error = "deadline"
                break
            readable, _, _ = select.select(list(open_fds), [], [], remaining)
            if not readable:
                error = "deadline"
                break
            for fd in readable:
                chunk = os.read(fd, 65536)
                if not chunk:
                    del open_fds[fd]
                    continue
                if open_fds[fd] == "stdout":
                    out += chunk
                    if len(out) > stdout_limit:
                        error = "stdout-overflow"
                        break
            if error is not None:
                break
        if error is None:
            # Kill the group while the leader is still unreaped: its pid (and
            # thus the pgid) cannot be reused until it is reaped, so this cannot
            # signal an unrelated group. A child that closed its pipes but kept
            # running is killed here. Then reap with the remaining deadline so a
            # stuck wait cannot outlast the chain.
            _kill_group(pgid)
            remaining = max(deadline - time.monotonic(), 0.0)
            try:
                proc.wait(timeout=remaining)
            except subprocess.TimeoutExpired:
                _kill_group(pgid)
                proc.wait()
        else:
            _kill_group(pgid)
            proc.wait()
    finally:
        for stream in (proc.stdout, proc.stderr):
            try:
                stream.close()
            except OSError:
                pass
    if error is not None:
        raise ReplayError(error)
    return bytes(out)


def repo_root():
    """Resolve the repository root, or fall back to this script's parent."""
    try:
        result = subprocess.run(
            ["git", "rev-parse", "--show-toplevel"],
            capture_output=True,
            text=True,
        )
        if result.returncode == 0 and result.stdout.strip():
            return result.stdout.strip()
    except OSError:
        pass
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _refuse_symlink_components(local, absolute):
    """Refuse a symlink anywhere from ``local`` down to ``absolute``.

    The walk uses ``lstat`` so a link is named, never followed.
    """
    relative = os.path.relpath(absolute, local)
    current = local
    for part in relative.split(os.sep):
        if part in ("", "."):
            continue
        current = os.path.join(current, part)
        try:
            info = os.lstat(current)
        except FileNotFoundError:
            continue
        except OSError:
            raise ReplayError("staging")
        if stat.S_ISLNK(info.st_mode):
            raise ReplayError("symlink")


def ensure_local(path):
    """Return ``path`` resolved only if it stays inside ``<repo>/.local/``.

    The repo root and ``<repo>/.local`` are resolved, the target (or its parent
    when it does not exist) is resolved, and the result must be contained by
    ``.local`` and must not be the repo root. A symlink component is refused
    before it can be followed. The typed reason never carries the path.
    """
    repo = os.path.realpath(repo_root())
    local = os.path.realpath(os.path.join(repo, ".local"))
    absolute = os.path.abspath(path)
    if absolute == repo:
        raise ReplayError("local-containment")
    try:
        under = os.path.commonpath([local, absolute]) == local
    except ValueError:
        under = False
    if under:
        _refuse_symlink_components(local, absolute)
    if os.path.lexists(absolute):
        resolved = os.path.realpath(absolute)
    else:
        parent = os.path.dirname(absolute)
        resolved = os.path.join(os.path.realpath(parent), os.path.basename(absolute))
    if resolved == repo:
        raise ReplayError("local-containment")
    try:
        contained = os.path.commonpath([local, resolved]) == local
    except ValueError:
        contained = False
    if not contained:
        raise ReplayError("local-containment")
    return resolved


def _record_fields(data):
    """Parse a private authority record's ``key=value`` lines into a dict."""
    fields = {}
    for line in data.decode("utf-8", "replace").splitlines():
        if "=" in line:
            key, value = line.split("=", 1)
            fields[key.strip()] = value.strip()
    return fields


def _sha256_file(path):
    """SHA-256 of one regular file, opened ``O_NOFOLLOW`` and never a FIFO."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except OSError as error:
        raise ReplayError("symlink" if error.errno == errno.ELOOP else "staging")
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise ReplayError("staging")
        hasher = hashlib.sha256()
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            hasher.update(chunk)
        return hasher.hexdigest()
    finally:
        os.close(fd)


def validate_authority(repo, path, disc):
    """Require the dated v0.6 replay record for this disc before ``--disc``.

    The record must be a dated regular file with no group or other permission
    bits under ``<repo>/.local/authority/``; its ``date`` must be the current
    milestone date and its ``cue`` basename or ``cue-sha256`` must match the
    run's disc. Every refusal is the path-free ``no-authority`` token.
    """
    if not path or not disc:
        raise ReplayError("no-authority")
    local = os.path.realpath(os.path.join(os.path.realpath(repo), ".local"))
    authority_dir = os.path.join(local, "authority")
    try:
        resolved = ensure_local(path)
    except ReplayError:
        raise ReplayError("no-authority")
    if os.path.dirname(resolved) != authority_dir:
        raise ReplayError("no-authority")
    name = os.path.basename(resolved)
    if not (name.startswith("v0.6-replay-" + MILESTONE_DATE)
            and name.endswith(".md")):
        raise ReplayError("no-authority")
    try:
        info = os.lstat(resolved)
    except OSError:
        raise ReplayError("no-authority")
    if not stat.S_ISREG(info.st_mode) or (info.st_mode & 0o077):
        raise ReplayError("no-authority")
    try:
        fields = _record_fields(_read_regular(resolved))
    except ReplayError:
        raise ReplayError("no-authority")
    record_cue = fields.get("cue", "")
    record_sha = fields.get("cue-sha256", "")
    if fields.get("date") != MILESTONE_DATE or not record_cue or not record_sha:
        raise ReplayError("no-authority")
    # The run's disc must be the record's disc: same basename or same digest.
    if os.path.basename(disc) == os.path.basename(record_cue):
        return
    try:
        digest = _sha256_file(disc)
    except ReplayError:
        raise ReplayError("no-authority")
    if digest != record_sha:
        raise ReplayError("no-authority")


def validate_input_authority(repo, path, disc, token):
    """Require the dated record to name exactly this input token.

    The record must first pass :func:`validate_authority`, then carry a dated
    ``input=<token>`` scope line whose ``input-date`` is the milestone date. A
    missing or different token is the path-free ``no-authority`` refusal, so a
    private input run can never exceed the maintainer's named grant.
    """
    validate_authority(repo, path, disc)
    try:
        resolved = ensure_local(path)
        fields = _record_fields(_read_regular(resolved))
    except ReplayError:
        raise ReplayError("no-authority")
    if fields.get("input") != token:
        raise ReplayError("no-authority")
    if fields.get("input-date") != MILESTONE_DATE:
        raise ReplayError("no-authority")


def _read_regular(path):
    """Read one regular file with ``O_NOFOLLOW``; never follow a link or a FIFO."""
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except OSError as error:
        raise ReplayError("symlink" if error.errno == errno.ELOOP else "staging")
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise ReplayError("staging")
        chunks = []
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            chunks.append(chunk)
        return b"".join(chunks)
    finally:
        os.close(fd)


def read_predicate(path):
    """Read and validate the private screen-predicate config.

    The config has exactly ``schema``, ``frame-min`` and ``stable-min``; the
    schema token is fixed and both counts are positive integers. A missing,
    malformed, extra-key, non-positive, path-like or out-of-``.local`` config is
    the path-free ``predicate-malformed``. The values are never printed.
    """
    if not path:
        raise ReplayError("predicate-malformed")
    try:
        resolved = ensure_local(path)
        data = _read_regular(resolved)
    except ReplayError:
        raise ReplayError("predicate-malformed")
    try:
        text = data.decode("ascii")
    except UnicodeDecodeError:
        raise ReplayError("predicate-malformed")
    fields = {}
    for line in text.splitlines():
        if not line.strip():
            continue
        if "=" not in line:
            raise ReplayError("predicate-malformed")
        key, value = line.split("=", 1)
        if key in fields:
            raise ReplayError("predicate-malformed")
        fields[key] = value
    if set(fields) != set(PREDICATE_KEYS):
        raise ReplayError("predicate-malformed")
    if fields["schema"] != PREDICATE_SCHEMA:
        raise ReplayError("predicate-malformed")
    predicate = {}
    for key in ("frame-min", "stable-min"):
        value = fields[key]
        if not value or any(ch not in "0123456789" for ch in value):
            raise ReplayError("predicate-malformed")
        number = int(value, 10)
        if number <= 0:
            raise ReplayError("predicate-malformed")
        predicate[key] = number
    return predicate


def read_ledger(path):
    """Read and validate every row of the append-only JSONL ledger.

    A missing ledger is empty. Every row is validated; a malformed row fails
    the whole ledger as ``ledger-malformed`` and is never skipped or repaired.
    """
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except FileNotFoundError:
        return []
    except OSError as error:
        raise ReplayError("symlink" if error.errno == errno.ELOOP
                          else "ledger-malformed")
    try:
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise ReplayError("ledger-malformed")
        chunks = []
        while True:
            chunk = os.read(fd, 65536)
            if not chunk:
                break
            chunks.append(chunk)
    finally:
        os.close(fd)
    rows = []
    for line in b"".join(chunks).splitlines():
        if not line.strip():
            continue
        try:
            row = json.loads(line.decode("utf-8"))
        except (UnicodeDecodeError, ValueError):
            raise ReplayError("ledger-malformed")
        _validate_row(row)
        rows.append(row)
    return rows


def read_floor(floor_path):
    """Read and validate the tracked floor; a malformed floor is refused.

    The floor is read with the floor-read-specific ``O_NOFOLLOW`` flags and is
    never written by the harness.
    """
    try:
        data = _read_regular(floor_path)
    except ReplayError:
        raise ReplayError("floor-malformed")
    try:
        floor = json.loads(data.decode("utf-8"))
    except (UnicodeDecodeError, ValueError):
        raise ReplayError("floor-malformed")
    if not isinstance(floor, dict) or set(floor) != set(FLOOR_KEYS):
        raise ReplayError("floor-malformed")
    if floor["schema"] != FLOOR_SCHEMA:
        raise ReplayError("floor-malformed")
    for axis, enum in RANKED_AXES:
        if floor[axis] not in enum:
            raise ReplayError("floor-malformed")
    if floor["blocker"] not in BLOCKER:
        raise ReplayError("floor-malformed")
    return floor


def _write_all(fd, data):
    """Write every byte, looping over a short ``os.write`` and typing a failure."""
    view = memoryview(data)
    while view:
        try:
            written = os.write(fd, view)
        except OSError:
            raise ReplayError("staging")
        if written <= 0:
            raise ReplayError("staging")
        view = view[written:]


def _make_private_dir(path):
    """Create ``path`` if missing and force it to mode 0700, typed on failure."""
    try:
        os.makedirs(path, mode=0o700, exist_ok=True)
        os.chmod(path, 0o700)
    except OSError:
        raise ReplayError("staging")
    return path


def append_row(path, row):
    """Append exactly one validated row to the private append-only ledger."""
    _validate_row(row)
    ledger_path = ensure_local(path)
    _make_private_dir(os.path.dirname(ledger_path))
    line = json.dumps(row, sort_keys=True, separators=(",", ":")).encode("utf-8")
    try:
        fd = os.open(
            ledger_path,
            os.O_WRONLY | os.O_CREAT | os.O_APPEND | os.O_NOFOLLOW,
            0o600,
        )
    except OSError:
        raise ReplayError("staging")
    try:
        _write_all(fd, line + b"\n")
    finally:
        os.close(fd)


def _token_ok(token):
    """A FILE token is a single path component under the cue's own directory."""
    if not token or token in (".", ".."):
        return False
    if token.startswith("/"):
        return False
    if "/" in token or "\\" in token:
        return False
    if ":" in token:
        return False
    if any(ch in token for ch in "*?[]"):
        return False
    return True


def cue_file_tokens(text):
    """Return the FILE tokens of a cue, quoted or unquoted, refusing a bad one."""
    tokens = []
    for line in text.splitlines():
        parts = line.strip().split(None, 1)
        if not parts or parts[0].upper() != "FILE":
            continue
        rest = parts[1] if len(parts) > 1 else ""
        if rest.startswith('"'):
            end = rest.find('"', 1)
            if end < 0:
                raise ReplayError("cue-token")
            token = rest[1:end]
        else:
            token = rest.split(None, 1)[0] if rest else ""
        if not _token_ok(token):
            raise ReplayError("cue-token")
        tokens.append(token)
    return tokens


def _copy_regular(source, destination):
    """Copy one regular file with ``O_NOFOLLOW`` at both ends, into ``.local``.

    The source is opened ``O_NONBLOCK`` and fstat'd before any read, so a FIFO
    or device cannot hang the harness; a non-regular source is refused typed.
    """
    destination = ensure_local(destination)
    try:
        source_fd = os.open(source, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
    except OSError as error:
        raise ReplayError("symlink" if error.errno == errno.ELOOP else "staging")
    try:
        info = os.fstat(source_fd)
        if not stat.S_ISREG(info.st_mode):
            raise ReplayError("staging")
        try:
            dest_fd = os.open(
                destination,
                os.O_WRONLY | os.O_CREAT | os.O_EXCL | os.O_NOFOLLOW,
                0o600,
            )
        except OSError:
            raise ReplayError("staging")
        try:
            while True:
                try:
                    chunk = os.read(source_fd, 65536)
                except OSError:
                    raise ReplayError("staging")
                if not chunk:
                    break
                _write_all(dest_fd, chunk)
        finally:
            os.close(dest_fd)
    finally:
        os.close(source_fd)


def stage_ovb(container, stage_dir):
    """Stage an authored container as one regular file under ``stage_dir``."""
    destination = ensure_local(os.path.join(stage_dir, "container.ovb"))
    _copy_regular(container, destination)
    return destination


def stage_disc(cue_path, stage_dir):
    """Stage a cue and each referenced file under ``stage_dir``."""
    text = _read_regular(cue_path).decode("utf-8", "replace")
    tokens = cue_file_tokens(text)
    cue_name = os.path.basename(cue_path)
    if not _token_ok(cue_name):
        raise ReplayError("cue-token")
    cue_dir = os.path.dirname(os.path.abspath(cue_path))
    for token in tokens:
        _copy_regular(os.path.join(cue_dir, token),
                      os.path.join(stage_dir, token))
    destination = os.path.join(stage_dir, cue_name)
    _copy_regular(cue_path, destination)
    return destination


def build_driver(repo, state_dir):
    """Build tools/replay-driver.c with the shared core into <state>/bin/."""
    bin_dir = ensure_local(os.path.join(state_dir, "bin"))
    _make_private_dir(bin_dir)
    output = ensure_local(os.path.join(bin_dir, "replay-driver"))
    compiler = os.environ.get("CC", "cc")
    argv = [
        compiler, "-std=c11", "-O2", "-Wall", "-Wextra", "-Wpedantic",
        "-Werror", "-Isrc",
        "src/pcfx_machine.c", "src/pcfx_adpcm.c", "src/pcfx_video.c",
        "src/pcfx_disc.c", "src/ovadrive_media.c", "src/ovadrive_sha256.c",
        "tools/replay-driver.c", "-o", output,
    ]
    try:
        result = subprocess.run(argv, cwd=repo, capture_output=True)
    except OSError:
        raise ReplayError("build")
    if result.returncode != 0:
        raise ReplayError("build")
    return output


def _parse_args(argv):
    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--driver")
    parser.add_argument("--ovb")
    parser.add_argument("--disc")
    parser.add_argument("--bios")
    parser.add_argument("--frames", type=int, default=1)
    parser.add_argument("--attempts", type=int, default=200000000)
    parser.add_argument("--ms", type=int, default=120000)
    parser.add_argument("--deadline-ms", type=int, default=DEFAULT_DEADLINE_MS)
    parser.add_argument("--state-dir")
    parser.add_argument("--private", action="store_true")
    parser.add_argument("--authority")
    parser.add_argument("--ledger")
    parser.add_argument("--floor")
    parser.add_argument("--runs", type=int, default=1)
    parser.add_argument("--predicate")
    parser.add_argument("--screen", action="store_true")
    parser.add_argument("--input")
    parser.add_argument("--input-frame", type=int, default=0)
    parser.add_argument("--input-cases", action="store_true")
    return parser.parse_args(argv)


def _run_once(driver, media_path, mode_flag, args, frames=None, extra=None):
    """Run the driver once and return its parsed evidence dict."""
    child_argv = [
        driver, "--replay", media_path, str(args.attempts), str(args.ms),
        "--frames", str(args.frames if frames is None else frames),
    ] + mode_flag + list(extra or [])
    output = run_bounded_child(child_argv, args.deadline_ms, STDOUT_LIMIT)
    return parse_evidence(output)


def _phase_failed(row, reason, detail=""):
    """Print the typed phase=failed line: axes and first blocker, no count.

    ``detail`` carries only typed booleans (the predicate and baseline results)
    so the dated record can state them without an exact count.
    """
    sys.stderr.write(
        "phase=failed admission=%s boot=%s frame=%s stop=%s "
        "first-blocker=%s reason=%s%s\n"
        % (row["admission"], row["boot"], row["frame"], row["stop"],
           row["blocker"], reason, detail))


def _predicate_result(evidence):
    """The predicate fields a two-run and baseline comparison needs."""
    return {
        "predicate_met": _flag(evidence, "predicate_met"),
        "predicate_stable": _flag(evidence, "predicate_stable"),
        "predicate_frame": _count(evidence, "predicate_frame"),
        "boot_before_predicate": _flag(evidence, "boot_before_predicate"),
    }


def _run_screen(args, media_path, mode_flag, driver, floor, existing,
                ledger_path, predicate_path):
    """Two cold screen runs plus both baselines at the pre-registered frame.

    Two rows are appended only when the runs agree on the five axes and the
    predicate result, both baselines are ``predicate_met=0`` at the same frame
    and the runs classify as ``frame=game-screen``. Otherwise it prints
    ``phase=failed`` with the furthest axes and first blocker and appends
    nothing.
    """
    predicate = read_predicate(predicate_path)
    frame_bound = predicate["frame-min"]
    extra = ["--screen-predicate", predicate_path]

    rows = []
    results = []
    for _ in range(2):
        evidence = _run_once(driver, media_path, mode_flag, args,
                             frames=frame_bound, extra=extra)
        rows.append(classify(evidence))
        results.append(_predicate_result(evidence))

    axes = ("admission", "boot", "frame", "stop", "blocker")
    if any(rows[0][axis] != rows[1][axis] for axis in axes) or \
            results[0] != results[1]:
        _phase_failed(rows[0], "two-run-disagreement")
        return 1

    baselines = {}
    for name in BASELINES:
        evidence = _run_once(driver, media_path, mode_flag, args,
                             frames=frame_bound,
                             extra=extra + ["--baseline", name])
        baselines[name] = classify_baseline(evidence)

    detail = " predicate-met=%d baseline-no-disc=%d baseline-data-read-failed=%d" % (
        results[0]["predicate_met"], baselines["no-disc"]["predicate_met"],
        baselines["data-read-failed"]["predicate_met"])
    if any(baseline["predicate_met"] for baseline in baselines.values()):
        _phase_failed(rows[0], "baseline-predicate-true", detail)
        return 1
    if any(baseline["predicate_frame"] != results[0]["predicate_frame"]
           for baseline in baselines.values()):
        _phase_failed(rows[0], "baseline-frame-mismatch", detail)
        return 1
    # A failed-predicate screen run must still hold the floor and the ledger
    # maximum: a screen attempt below the achieved axes is a regression, never a
    # quiet phase=failed. This runs before any row is appended.
    for row in rows:
        check_regression(floor, existing, row)
    # A game-screen claim needs both the frame and a reached run; a non-none
    # stop is never appended even if the frame looks like a screen.
    if rows[0]["frame"] != "game-screen" or rows[0]["stop"] != "none":
        _phase_failed(rows[0], rows[0]["blocker"], detail)
        return 1

    for row in rows:
        append_row(ledger_path, row)
    sys.stdout.write(
        json.dumps(rows[0], sort_keys=True, separators=(",", ":")) + "\n")
    return 0


def _run_input(args, media_path, mode_flag, driver, floor, existing):
    """One named-input run: a typed flip verdict, no ledger row.

    The row is checked against the floor and the ledger maximum but is not
    appended: the input result is a separate claim from the admission/boot/frame
    axes. The verdict is counts-and-booleans only.
    """
    extra = ["--input", "%s@%d" % (args.input, args.input_frame)]
    evidence = _run_once(driver, media_path, mode_flag, args,
                         frames=input_frame_bound(args.input_frame), extra=extra)
    row = classify(evidence)
    check_regression(floor, existing, row)
    flip = _flag(evidence, "input_flip")
    button = evidence.get("input_button", "none")
    before = _flag(evidence, "input_before")
    after = _flag(evidence, "input_after")
    sys.stdout.write(
        json.dumps(row, sort_keys=True, separators=(",", ":")) + "\n")
    sys.stderr.write("input=%s button=%s before=%d after=%d\n"
                     % ("flip" if flip else "no-flip", button, before, after))
    return 0


def _run_input_cases(args, media_path, mode_flag, driver, floor, existing):
    """Two input runs and two no-input runs at the same frame bound.

    The different-button negative control is proven on the authored fixture by
    the public witness (`replay-input-different-button`), so the private disc is
    driven only with the one named token the authority record names. Every case
    uses the same effective frame bound, so a menu that appears after the input
    frame cannot make the no-input control fail spuriously. A no-flip result
    still records both typed control booleans; no ledger row is appended.
    """
    token = args.input
    frame = args.input_frame
    bound = input_frame_bound(frame)
    input_extra = ["--input", "%s@%d" % (token, frame)]

    input_flips = []
    for _ in range(2):
        evidence = _run_once(driver, media_path, mode_flag, args, frames=bound,
                             extra=input_extra)
        row = classify(evidence)
        check_regression(floor, existing, row)
        input_flips.append(_flag(evidence, "input_flip"))

    no_input = []
    no_input_flips = []
    for _ in range(2):
        evidence = _run_once(driver, media_path, mode_flag, args, frames=bound)
        row = classify(evidence)
        check_regression(floor, existing, row)
        no_input_flips.append(_flag(evidence, "input_flip"))
        no_input.append(json.dumps(row, sort_keys=True, separators=(",", ":")))

    input_ok = input_flips == [1, 1]
    no_input_ok = no_input_flips == [0, 0] and no_input[0] == no_input[1]
    if input_ok and no_input_ok:
        sys.stdout.write("input=flip button=%s input-runs=1-99\n" % token)
        return 0
    sys.stderr.write(
        "input=no-flip button=%s input-runs=1-99 input-runs-flip=%d "
        "no-input-identical=%d\n"
        % (token, 1 if input_ok else 0, 1 if no_input_ok else 0))
    return 1


def main(argv):
    args = _parse_args(argv)
    if not hasattr(os, "O_NOFOLLOW"):
        sys.stderr.write("replay=error reason=no-nofollow\n")
        return 2
    # Refuse a production deadline that does not exceed the driver watchdog.
    if args.deadline_ms <= MIN_PRODUCTION_DEADLINE_MS:
        sys.stderr.write("replay=error reason=deadline-chain\n")
        return 2
    if args.runs not in (1, 2):
        sys.stderr.write("replay=error reason=usage\n")
        return 2
    if bool(args.ovb) == bool(args.disc):
        sys.stderr.write("replay=error reason=usage\n")
        return 2
    if args.disc and not args.bios:
        sys.stderr.write("replay=error reason=usage\n")
        return 2
    if args.bios and not args.disc:
        sys.stderr.write("replay=error reason=usage\n")
        return 2
    if args.screen:
        if not args.disc or not args.bios or not args.predicate \
                or not args.private or not args.authority or args.runs != 2:
            sys.stderr.write("replay=error reason=usage\n")
            return 2
    elif args.predicate:
        sys.stderr.write("replay=error reason=usage\n")
        return 2
    if args.input is not None:
        if args.input not in PAD_TOKENS or args.input_frame <= 0 \
                or args.input_frame > 10000 or args.screen:
            sys.stderr.write("replay=error reason=usage\n")
            return 2
    if args.input_cases:
        if args.input is None or not args.disc or not args.bios \
                or not args.private or not args.authority:
            sys.stderr.write("replay=error reason=usage\n")
            return 2

    repo = repo_root()
    # CI is present when the variable exists, regardless of its value: `CI=`
    # must not bypass the private-run refusal.
    if "CI" in os.environ and args.disc and not args.private:
        sys.stderr.write("replay=error reason=ci-without-private\n")
        return 2
    if args.disc and args.private:
        try:
            if args.input is not None:
                validate_input_authority(repo, args.authority, args.disc,
                                         args.input)
            else:
                validate_authority(repo, args.authority, args.disc)
        except ReplayError as error:
            sys.stderr.write("replay=error reason=%s\n" % error.reason)
            return 2

    os.umask(0o077)
    stage_dir = None
    try:
        state_dir = ensure_local(args.state_dir
                                 or os.path.join(repo, ".local", "replay"))
        _make_private_dir(state_dir)
        floor_path = args.floor or os.path.join(repo, "tests", "rung-floor.json")
        floor = read_floor(floor_path)
        ledger_path = ensure_local(
            args.ledger or os.path.join(state_dir, "ledger.jsonl"))
        existing = read_ledger(ledger_path)
        run_id = "run-%d-%d" % (os.getpid(), time.time_ns())
        stage_dir = ensure_local(os.path.join(state_dir, "staged", run_id))
        _make_private_dir(stage_dir)

        if args.ovb:
            media_path = stage_ovb(args.ovb, stage_dir)
            mode_flag = ["--ovb"]
        else:
            media_path = stage_disc(args.disc, stage_dir)
            mode_flag = ["--bios", args.bios]
        driver = args.driver or build_driver(repo, state_dir)

        if args.input_cases:
            return _run_input_cases(args, media_path, mode_flag, driver, floor,
                                    existing)
        if args.input is not None:
            return _run_input(args, media_path, mode_flag, driver, floor,
                              existing)
        if args.screen:
            predicate_path = ensure_local(args.predicate)
            read_predicate(predicate_path)
            return _run_screen(args, media_path, mode_flag, driver, floor,
                               existing, ledger_path, predicate_path)

        rows = [classify(_run_once(driver, media_path, mode_flag, args))
                for _ in range(args.runs)]
        if args.runs == 2:
            for axis in ("admission", "boot", "frame", "stop", "blocker"):
                if rows[0][axis] != rows[1][axis]:
                    sys.stderr.write(
                        "replay=error reason=two-run-disagreement\n")
                    return 2

        # Every row must hold the floor and the ledger maximum before any row
        # is appended, so a regression appends nothing.
        for row in rows:
            check_regression(floor, existing, row)
        for row in rows:
            append_row(ledger_path, row)

        sys.stdout.write(
            json.dumps(rows[0], sort_keys=True, separators=(",", ":")) + "\n"
        )
        return 0
    except ReplayError as error:
        sys.stderr.write("replay=error reason=%s\n" % error.reason)
        return 1
    except OSError:
        # A staging or filesystem error must be typed, never a traceback with a
        # path in it.
        sys.stderr.write("replay=error reason=staging\n")
        return 1
    finally:
        if stage_dir is not None:
            shutil.rmtree(stage_dir, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
