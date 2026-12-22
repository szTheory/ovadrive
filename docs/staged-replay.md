# Staged replay

`tools/staged_replay.py` is the private-only replay harness. It takes a disc
path at run time, stages regular files under `<repo>/.local/replay/staged/`,
runs the shipped core through a qualified BIOS and the disc (or an authored
`OVABOOT1` container), and prints exactly one JSON line from a fixed schema. A
private append-only ledger records one validated row per run, and a tracked
`tests/rung-floor.json` holds the durable public claim. This document is the
replay contract: schema, enums, classifier, deadline chain, guard, ledger,
floor, CLI, tests and the private-run procedure.

## Private-run boundary

The harness writes only under the resolved `<repo>/.local/` and reads the disc
and BIOS at run time. The tracked tree carries no title, cue filename, path,
serial, digest, volume label, raw PC, address or exact count; the JSON line and
the ledger carry only closed enum values and bucket strings. The disc, BIOS,
authority record, ledger and any raw logs stay in ignored local storage. A
planted sentinel plus a tracked-tree scan prove no retail value leaks.

## Driver evidence

`tools/replay-driver.c` is a bounded C driver linked against the shipped core.
It emits one path-free `key=value` evidence line; it never emits an axis or a
rung. Its fields are the admission result (`admitted`, `data_read`,
`magic_match`, `start_nonzero`, `count_in_range`, `sectors_bucket`,
`refusal`), the run result (`ram_entered`, `ram_returned`, `frames`,
`frame_nonuniform`, `drive_sectors`, `outcome`, `attempts`, and the pre-flight
`renderer`), the observation `layers=` enablement evidence, the screen predicate
fields (`predicate_met`, `predicate_stable`, `predicate_frame`,
`boot_before_predicate`, `game_screen`) and a baseline token (`baseline`) and,
on a guest stop, the typed `fault`, `pc`, `opcode` and the two approved extra
values (a refused KING `register`, and a refused `drive-command` with `atn`).
The harness stages the input under `.local/replay/staged/<run-id>/`, runs the
driver in its own process group and parses the one evidence line into a dict.
`predicate_frame` is an exact private count: the harness compares it across runs
and never prints it.

## One-line JSON schema

The line has exactly these seven keys and is printed sorted:

```json
{"admission":"data-read","blocker":"boot-not-entered","boot":"attempted","counts":{"frames":"1-99","sectors":"1-99"},"frame":"bios-menu","schema":"ovadrive-replay/1","stop":"screen-not-reached"}
```

| Key | Values |
|-----|--------|
| `schema` | `ovadrive-replay/1` |
| `admission` | `refused`, `cue-admitted`, `data-read` |
| `boot` | `not-attempted`, `attempted`, `entered`, `returned` |
| `frame` | `none`, `backdrop`, `bios-menu`, `game-screen` |
| `stop` | `none`, `deadline`, `guest-fault`, `drive-refused`, `kestrel-unimplemented`, `vdc-unimplemented`, `rainbow-unimplemented`, `screen-not-reached` |
| `blocker` | `none`, `admission-refused`, `data-read-failed`, `boot-not-entered`, `frame-not-composed`, `bios-menu-not-reached`, `deadline`, `guest-fault`, `drive-refused`, `kestrel-unimplemented`, `vdc-unimplemented`, `rainbow-unimplemented`, `screen-predicate-absent`, `renderer-vdc`, `renderer-rainbow` |
| `counts` | `frames` and `sectors`, each a bucket |

The rank order is `refused < cue-admitted < data-read`,
`not-attempted < attempted < entered < returned` and
`none < backdrop < bios-menu < game-screen`. `tests/replay-schema.txt` pins
every key, enum, bucket and rank order, and the schema witness compares it to
the harness constants line by line.

## Bucket boundaries

| Bucket | Count |
|--------|-------|
| `0` | zero |
| `1-99` | 1 to 99 |
| `100-999` | 100 to 999 |
| `1000-9999` | 1,000 to 9,999 |
| `10000+` | 10,000 or more |

The bucket is the only count information in the record; an exact count is never
printed.

## Classifier rules

The harness derives every axis from evidence; it never trusts a self-reported
rung. An unknown evidence key, including `rung`, is a `driver-protocol` error.

| Evidence | Result |
|----------|--------|
| `admitted=0` | `admission=refused`, `blocker=admission-refused` |
| `admitted=1 data_read=0` | `admission=cue-admitted`, `blocker=data-read-failed` |
| a boot or frame claim without a data read | refused as `inconsistent-boot-without-data-read` |
| a game-screen claim without a data read | refused as `inconsistent-frame-without-data-read` |
| a return without an entry | refused as `inconsistent-return-without-entry` |
| an unknown outcome | refused as `inconsistent-outcome` |
| a reached run with zero composed frames | refused as `reached-without-frame` |
| `game_screen=1` without the predicate evidence | refused as `game-screen-predicate-absent` |
| `game_screen=1` with `predicate_met`, `predicate_stable` or `boot_before_predicate` false | refused as `game-screen-without-provenance` |
| `game_screen=1` on a uniform frame | refused as `driver-protocol` |
| `game_screen=1` on a run that did not reach the frame limit | refused as `game-screen-without-reached` |
| `game_screen=1`, `predicate_met=1`, `predicate_stable=1` and `boot_before_predicate=1` on a reached run | `frame=game-screen`, `stop=none`, `blocker=none` |
| `outcome=budget-exhausted` | `stop=deadline` |
| a drive refusal on an unmapped I/O port | `stop=drive-refused` |
| a refused KING data access | `stop=kestrel-unimplemented` |
| any other guest stop | `stop=guest-fault` |
| a reached run | `stop=screen-not-reached` |
| `renderer=vdc` with a data read and a backdrop frame | `blocker=renderer-vdc` |
| `renderer=rainbow` with a data read and a backdrop frame | `blocker=renderer-rainbow` |
| a renderer token without a data read or with a non-backdrop frame | refused as `driver-protocol` |
| `renderer=king-bg0` or `renderer=none` | no blocker change |

The blocker precedence is pinned: a stop maps to its own blocker first, then a
`renderer-vdc` or `renderer-rainbow` blocker from a backdrop frame, then
`boot-not-entered`, `frame-not-composed`, `bios-menu-not-reached` and
`screen-predicate-absent`. The renderer token and the frame axis use the same
any-frame non-uniformity: a VDC or RAINBOW layer that composed any frame is
never a blocker merely because the last frame happened to be uniform. The
renderer tokens are the Phase 23 pre-flight's decision: a guest that enables VDC
or RAINBOW and composes only the backdrop has a renderer blocker, never a
screen claim. See [screen-preflight.md](screen-preflight.md). `frame=game-screen`
is reachable only through the pre-registered predicate below on a reached run; a
game-screen claim without it, or on a budget/guest-stop run, is refused.
`frame-not-composed` stays a pinned value but is unreachable: a reached run must
have a frame, and a zero-frame budget or guest stop maps to its own blocker
first. An attempt or runtime budget that ends the run without the frame limit is
reported as `outcome=budget-exhausted` (exit 4), never as a reached run, so a
timed-out run cannot record a boot/frame-derived blocker.

## Screen predicate and baselines

A game-screen claim is earned by a pre-registered predicate, never fitted after
the run. The private config at `.local/replay/screen-predicate.json` holds
exactly:

```text
schema=ovadrive-screen-predicate/1
frame-min=N
stable-min=M
```

`frame-min` and `stable-min` are positive integers chosen before the runs. The
harness reads the config with `ensure_local` and `O_NOFOLLOW`, requires the exact
keys and the fixed schema token, and refuses a missing, malformed, extra-key,
non-positive, path-like or out-of-`.local` config as `predicate-malformed`. The
values are never printed and never enter a tracked file.

The driver reads the same config once and evaluates the predicate on the
completed frames: `predicate_met=1` only when the frame counter is at or after
`frame-min`, the composed frame is stable for `stable-min` consecutive frames
and the last frame is composed (non-uniform); `predicate_stable=1` only when the
stability window holds; `boot_before_predicate=1` only when the guest entered
and returned from RAM before the predicate frame. A game-screen claim requires
all three, and only then is `frame=game-screen` emitted.

Two controls defeat a false positive, sampled at the same frame and with the
same predicate:

- `--baseline no-disc`: reset with the verified BIOS and no disc.
- `--baseline data-read-failed`: admit the cue, then reset with the verified
  BIOS and no disc data.

Both emit `data_read=0` and the predicate fields. A baseline that meets the
predicate is refused as `baseline-predicate-true`; a data-read-failed baseline
that read disc data is `baseline-mismatch`; a baseline sampled at a different
`predicate_frame` from the screen runs is `baseline-frame-mismatch`.

The `--screen` mode runs two cold screen processes and both baselines. It
appends two ledger rows only when the two runs agree on `admission`, `boot`,
`frame`, `stop`, `blocker` and the predicate result, both baselines are
`predicate_met=0` at the same frame and the runs classify as
`frame=game-screen` with `stop=none`. Otherwise it checks the failed run against
the floor, prints `phase=failed` with the furthest axes, the first blocker and
the typed `predicate-met` and `baseline-*` booleans, and appends nothing. A short
run is `phase=failed`, never a pass.

## Named input

A controller response is a separate claim from the admission, boot and frame
axes. The driver accepts `--input <button>@<frame>` where the button is one
token from the closed set (`up`, `down`, `left`, `right`, `i`, `ii`, `iii`,
`iv`, `v`, `vi`, `run`, `select`) and the frame is a positive count inside the
run. It sets the port-0 pad word from that frame onward, samples the composed
frame immediately before the input and after a fixed stability window, and
emits `input_flip`, `input_before`, `input_after`, `input_button` and
`input_frame`. `input_flip=1` only when the after-frame is stable for the
window and differs from the before-frame; the before/after values are typed
booleans and the frame count is private, never printed into a tracked row.

Three controls prove the response: two runs with the named token flip, two
no-input runs are identical and report `input_flip=0`, and a different button
at the same frame reports `input_flip=0`. The public witness authors an
OVABOOT1 container whose loader draws a BG0 window, polls the pad and
recolours the window when exactly one candidate button is held; it tries the
closed candidate set and records the one that flips. If no candidate flips the
witness fails `input-fixture-no-response` and no input claim is made. The
different-button control runs on that authored fixture; the private disc is
driven only with the one token the authority record names.

### Input authority

The v0.6 authority record excludes controller input. A private `--disc
--input` run is refused `no-authority` unless the dated record carries a
matching `input=<token>` scope line. The extension is a new dated block, not
an edit to the existing scope:

```text
input=<token>
input-scope=one-named-input-at-fixed-frame
input-date=2026-12-21
```

The authored `--ovb` path needs no authority. A private input run names
exactly one token; any other token is refused, so the private disc is never
driven with the different-button control.

### Input attempt

The 2026-12-21 named-input attempt ran under the dated authority extension. The
result is `input=no-flip`: two input runs with the named token did not flip the
frame, while the two no-input runs were identical. The different-button control
is the public witness's result. The record is counts and booleans only:

```text
input=no-flip
input-button=up
input-runs=1-99
input-runs-flip=0
no-input-identical=1
different-no-flip=1
```

The `different-no-flip=1` line is the public witness's authored-fixture control;
the private five-case mode does not drive a different token. The input frame is
the fixed private frame the public witness proved responsive; it stays only in
the private config. No input claim is made, and the input result does not
advance the floor.

### Deferred decisions

The phase close records two deferred decisions. The BIOS menu trace is
`deferred`: no recorded blocker names it, and the first blocker is the absent
screen predicate. Deck work is `not-authorized`: this phase names no specific
player-facing result, so no Deck time is requested. A partial close waits for
the Phase 24 release, a counts-only record and the dated descope decision.

## Deadline chain

The chain is driver budget <= `120000` ms < driver watchdog `130` s < harness
deadline `150000` ms. The harness refuses a production `--deadline-ms` at or
below `130000` ms (`deadline-chain`), runs the child in its own process group,
reads stdout with a 64 KiB bound and kills the whole group on a deadline or an
overflow. The driver's own `alarm` watchdog exits at `130` s even if an output
descriptor is blocked.

## Guard

Every write is confined to the resolved `<repo>/.local/` (real path, no symlink
component). Files are opened with `O_NOFOLLOW`, directories are mode `0700` and
staged files and the ledger are mode `0600`. A state directory outside
`.local/`, a symlink, a non-regular file, an unsafe cue `FILE` token and a
platform without `O_NOFOLLOW` are refused with typed, path-free reasons. In CI
a real-disc (`--disc`) run is refused without `--private` (`ci-without-private`)
and refused without a valid dated record under `.local/authority/`
(`no-authority`). The record must be a regular `0600` file whose name carries
the milestone date, whose `date` field equals that date, and whose `cue`
basename or `cue-sha256` matches the run's disc; an undated record, a record
for another disc, or a record with a group/other permission bit is refused. The
authored `--ovb` synthetic path is public and needs no private flag.

### Authority record

The private authority record is a plain `key=value` file under
`.local/authority/`, named `v0.6-replay-<milestone-date>.md` (a unique suffix
before `.md` is allowed for tests). It holds:

| Key | Meaning |
|-----|---------|
| `date` | The milestone date; it must equal the current milestone date. |
| `title` | The authorized title (private). |
| `cue` | The cue path (private); its basename or its digest authorizes the disc. |
| `cue-sha256` | The cue file's SHA-256 (private). |
| `volume-label` | Optional volume label (private). |

The record also carries free-form prose lines. Only `date`, `cue` and
`cue-sha256` gate a run; `title` and `volume-label` feed the privacy scan. The
harness reads the record `O_NOFOLLOW` and never echoes it.

## CLI

```
staged_replay.py --ovb CONTAINER [--runs N] [--ledger PATH] [--floor PATH]
staged_replay.py --disc CUE --bios BIOS --private --authority RECORD
                 [--runs N] [--ledger PATH] [--floor PATH]
staged_replay.py --disc CUE --bios BIOS --private --authority RECORD
                 --screen --runs 2 --predicate PATH
                 [--ledger PATH] [--floor PATH]
staged_replay.py --disc CUE --bios BIOS --private --authority RECORD
                 --input TOKEN --input-frame N [--input-cases]
                 [--ledger PATH] [--floor PATH]
```

| Option | Meaning |
|--------|---------|
| `--ovb CONTAINER` | the public authored synthetic path |
| `--disc CUE` | stage the cue and its referenced files under `.local/` |
| `--bios BIOS` | pass the qualified BIOS to the driver; accepted only with `--disc` |
| `--driver PATH` | use a prebuilt driver instead of building the source |
| `--state-dir PATH` | the state directory, which must stay under `.local/` |
| `--private` | the explicit private flag a CI real-disc run requires |
| `--authority PATH` | the dated authority record a CI private run requires |
| `--deadline-ms MS` | the harness deadline; a production value must exceed `130000` |
| `--frames N` | the completed-frame bound (default 1) |
| `--attempts N` | the attempt bound (default 200000000) |
| `--ms MS` | the driver runtime bound (default `120000`) |
| `--runs N` | `1` or `2`; any other value is a usage refusal |
| `--predicate PATH` | the private screen-predicate config; accepted only with `--screen` |
| `--screen` | run two cold screen processes and both baselines; requires `--runs 2` |
| `--input TOKEN` | the one closed pad token a private run may drive; requires `--input-frame` |
| `--input-frame N` | the positive frame at which the named input is applied (private) |
| `--input-cases` | run two input and two no-input runs at one frame bound; requires `--disc --private --authority --input` |
| `--ledger PATH` | the ledger path (default `<state-dir>/ledger.jsonl`) |
| `--floor PATH` | the tracked floor (default `tests/rung-floor.json`) |

The harness passes `--bios` and the staged `--disc` path through to the
driver's `--replay` mode and never echoes either path.

## Ledger and floor

The private ledger is JSONL: one validated row per run, appended with
`O_NOFOLLOW` and mode `0600` under `.local/replay/`. Every row is validated on
read against the exact keys, the closed enums and the bucket strings; a
malformed row fails the whole ledger as `ledger-malformed` and is never skipped
or repaired. The ledger maximum is computed component-wise over `admission`,
`boot` and `frame` using the pinned rank order.

The tracked `tests/rung-floor.json` is the durable public claim:

```json
{"schema":"ovadrive-rung-floor/1","admission":"data-read","boot":"returned","frame":"bios-menu","blocker":"screen-predicate-absent"}
```

It has exactly the keys `schema`, `admission`, `boot`, `frame` and `blocker`;
its `schema` is `ovadrive-rung-floor/1`; every value is in its closed enum and
it carries no count. A malformed floor is `floor-malformed`. The harness reads
the floor with `O_NOFOLLOW` and never writes it.

The claim is the component-wise maximum of the floor and every ledger row; the
blocker comes from the furthest entry (the floor when the floor is the
maximum). A run below the floor or below the ledger maximum on any ranked axis
fails `rung-regressed`. Because the floor is tracked separately, deleting the
highest ledger row cannot lower the claim: a run below the floor still fails.

## Current claim

As of 2026-12-21 the authorized staged disc (disc-id `bee8f033e486839a`) reaches
`admission=data-read`, `boot=returned` and `frame=bios-menu`; the first
remaining blocker is `screen-predicate-absent`. Two independent screen runs
agreed on the axes and the predicate result, and the tracked floor records the
same axes. The floor was advanced from the pre-run `frame=backdrop` claim so a
later run that regresses to the backdrop fails `rung-regressed` instead of
passing silently. The screen attempt appended no ledger row because the screen
harness appends rows only on a game-screen claim; the tracked floor is the
durable record. The disc-id is the only disc identifier a tracked or planning
file carries; the title, path and digest stay only in the private authority
record.

### Screen attempt

The 2026-12-21 pre-registered screen attempt failed honestly. The two cold runs
agreed on all five axes and the predicate result, both baselines (no-disc and
cue-admitted/data-read-failed) were `predicate_met=0` at the same frame, and the
registered predicate was not met (`predicate-met=0`). The achieved frame is a
non-uniform BIOS frame, not a stable game-owned screen; the first blocker is
`screen-predicate-absent`. No game-screen row was appended, but the tracked
floor was advanced to the achieved axes (see Current claim) so a regression
cannot pass silently. The dated outcome is `23-SCREEN.md`; a partial close needs
the Phase 24 release, a counts-only record and a dated descope decision.

## Tests

The public synthetic witness (`tests/staged_replay_witness.py`) needs no retail
media and no firmware.

- `replay-tracer-authored`: the authored `OVABOOT1` container runs end to end
  and prints one schema-valid line.
- `replay-deadline-kill`, `replay-stdout-overflow`, `replay-deadline-chain`:
  the process-group kill, the stdout bound and the pinned chain constants.
- `replay-schema`: `tests/replay-schema.txt` matches the harness constants.
- `replay-classifier-closed-axes`, `replay-classifier-inconsistent-boot`,
  `replay-classifier-game-screen-predicate`,
  `replay-classifier-game-screen-without-reached`,
  `replay-classifier-blocker-precedence`,
  `replay-classifier-renderer-blocker`: the classifier table, including the
  predicate-gated game-screen claim, the reached-run requirement, the VDC/RAINBOW
  renderer blockers and their data-read/backdrop precondition.
- `replay-driver-renderer-frame`: the driver's renderer token uses the same
  any-frame non-uniformity as the frame axis.
- `replay-baseline-true`, `replay-baseline-mismatch`, `replay-baseline-false`:
  a baseline that meets the predicate is refused, a data-read-failed baseline
  that read data is refused, and a false baseline is accepted.
- `replay-predicate-true`, `replay-predicate-false`,
  `replay-predicate-provenance`: the authored container meets a reachable
  predicate, a short window or an early frame does not, and the container's
  missing RAM provenance cannot become a screen claim.
- `replay-screen-runs`: the `--screen` harness appends two rows on agreement and
  prints `phase=failed` with no rows on disagreement.
- `replay-screen-nonreached`: a non-reached run whose frame looks like a
  game-screen is refused `game-screen-without-reached` and appends nothing.
- `replay-input-flip`, `replay-input-no-input-identical`,
  `replay-input-different-button`, `replay-input-authority`,
  `replay-input-config`, `replay-input-controls`: one named input flips the
  authored window in two runs, two no-input runs are identical, a different
  button does not flip on the authored fixture, a private input run without the
  dated scope line is refused `no-authority`, the private config is read back,
  and the private controls use only the named token at one frame bound.
- `replay-ledger-advance`, `replay-ledger-hold`, `replay-ledger-regression`,
  `replay-ledger-malformed`, `replay-ledger-deleted-max`: the five synthetic
  ledger cases, each with a temporary ledger and floor under
  `.local/replay/test-<pid>/`.
- `replay-runs-agree`, `replay-runs-disagree`, `replay-cli-real-path`: the
  two-run agreement appends two rows, a disagreement appends none, and the
  `--disc --bios` path passes the staged cue and the BIOS to the driver.
- `replay-budget-exhausted`: a one-attempt run reports `outcome=budget-exhausted`
  and exit 4, and classifies as `stop=deadline`, never a reached run.

The guard witness (`tests/replay_guard_witness.sh`) covers containment, the
symlink refusal, the CI flag, the dated record and an undated-record refusal
(`replay-guard-undated-record`). The privacy scan
(`tests/replay_private_scan.sh`) covers the five sentinel classes and a
fail-closed control. The `replay` stage of `tools/check.sh` runs the tracer,
the bounds, the schema, the classifier, the ledger, the two-run and CLI cases,
the screen predicate and baseline cases and the guard; the sanitizers stage
builds the driver with Clang ASan/UBSan and runs the tracer as
`sanitized-replay`.

## Private-run procedure

1. The maintainer's dated authority record under `.local/authority/` scopes the
   run. It holds the title, path and digest; the planning record carries only a
   random `disc-id`.
2. `OVADRIVE_QUALIFIED_BIOS` names the qualified BIOS.
3. Run twice: `--disc CUE --bios "$OVADRIVE_QUALIFIED_BIOS" --private
   --authority RECORD --runs 2`. The harness runs two independent processes and
   requires `admission`, `boot`, `frame`, `stop` and `blocker` to agree; on
   agreement it appends two rows, and on disagreement it prints
   `two-run-disagreement`, appends no row and exits 2.
4. For a screen attempt, add `--screen --runs 2 --predicate
   .local/replay/screen-predicate.json`. The harness runs two cold screen
   processes and both baselines, appends two rows only on a reached,
   predicate-true, baseline-false agreement and otherwise checks the failed run
   against the floor and prints `phase=failed` with no rows.
5. For a named input, first append one dated `input=<token>` block to the
   record (the existing scope stays unedited), then run `--disc CUE --bios
   "$OVADRIVE_QUALIFIED_BIOS" --private --authority RECORD --input TOKEN
   --input-frame N --input-cases`. The harness runs two input and two no-input
   runs at the same frame bound and reports `input=flip|no-flip` with the typed
   control booleans. The private disc is never driven with a token the record
   does not name; the different-button control runs on the authored fixture.
6. The real-run executor updates `tests/rung-floor.json` only from the achieved
   axes; the harness never writes it.

When the authority record, disc or BIOS is unavailable, the real run is skipped
and the phase checkpoints. No run may be fabricated, and the public authored
synthetic cases remain the proof.
