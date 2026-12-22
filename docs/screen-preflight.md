# Screen pre-flight

The Phase 23 pre-flight decides, before any retail run, whether the current
renderer can compose the layers the first game-owned screen needs. It runs only
on the authored fixtures, needs no retail media and no firmware, and spends
zero retail runs. The result is one typed capability record and one dated gate
decision.

## Authored fixtures

`tests/video_probe.sh` builds a probe bound to each fixture's digest and runs
each capability case twice into two scratch records. The pair must be
byte-identical, so a record-format or composition drift fails the pre-flight.

| Fixture | What it proves |
|---------|----------------|
| `OVABOOT1` container | The authored first screen; its visible layer and composition decide the renderer. |
| raw `bg0` image | The guest enables KING BG0; recorded as enablement only. |
| `positive` (VDC-A) image | The guest enables VDC-A; the composed frame is compared to the backdrop. |
| `vdcb` (VDC-B) image | The guest enables VDC-B; the composed frame is compared to the backdrop. |
| `rainbow` image | The guest enables RAINBOW; the composed frame is compared to the backdrop. |

The raw `bg0` record is enablement evidence and never overrides the `OVABOOT1`
composition decision.

## Enablement versus composition

Two different facts are recorded and must not be conflated:

- `layers=` is enablement: the guest set the layer's enable bit. It says
  nothing about whether the layer reached the frame.
- `composed=` is composition: at frame 8 the unmasked composed frame differs
  from the BG0-masked entry-0 backdrop (`differs_from_masked=1`). Only a
  composed layer can be the visible layer.

A layer can be enabled without being composed, and the record keeps both.

## Typed capability record

The pre-flight writes exactly these six lines to a scratch capability record:

```text
preflight=capability
first-screen=king-bg0
first-screen-composed=1
capability=bg0=1 vdc=0 rainbow=0
renderer=king-bg0
gate=pass
```

`first-screen` is the `OVABOOT1` visible layer and `first-screen-composed` is
its frame-8 composition. `capability=bg0=<0|1> vdc=<0|1> rainbow=<0|1>` is the
composed matrix: `bg0` from the first screen, `vdc` from either VDC fixture,
and `rainbow` from the RAINBOW fixture. `renderer=` is the first composed layer
in the fixed order `bg0`, `vdc`, `rainbow`, or `none`. The record carries no
path, title, serial, digest, volume label, raw PC, address or exact retail
count.

## Decision rule

- `gate=pass` **iff** the first-screen fixture's visible layer is composed
  (`first-screen=king-bg0` and `first-screen-composed=1`). `renderer=king-bg0`
  and the next plan is the screen attempt.
- Otherwise `gate=stop` and `renderer=vdc|rainbow|none`. A VDC or RAINBOW
  renderer records `blocker=renderer-vdc` or `blocker=renderer-rainbow`; a
  `none` renderer records `blocker=none` and stops without a screen claim.
- A stop is a dated maintainer descope decision: it renames the milestone or
  adds renderer work with a new timebox. The descope line is dated and is a new
  record, not an edit to an existing decision.
- The pre-flight spends zero retail runs. No retail command runs before the
  decision is recorded.

## Retail run

The retail guest's actual layers are recorded at run time in 23-02, not
assumed from the authored fixture. A backdrop frame with an enabled VDC or
RAINBOW layer is a renderer blocker (`renderer-vdc` or `renderer-rainbow`),
never a screen claim. The replay schema and classifier carry both blocker
tokens; a renderer blocker without a data read is refused as a protocol error.

## Result

**Date: 2026-12-21.** Two independent runs of the authored capability block
produced byte-identical capability records. The result carries counts, layer
names and typed tokens only.

The authored first screen (`OVABOOT1`) is `first-screen=king-bg0` with
`first-screen-composed=1`.

Enablement (`layers=`):

| Fixture | Enabled layer |
|---------|---------------|
| `OVABOOT1` first screen | `bg0=1`; every other layer 0 |
| raw `bg0` | `bg0=1` |
| VDC-A | `vdc-a=1` |
| VDC-B | `vdc-b=1` |
| RAINBOW | `rainbow=1` |

Composition (`composed=` at frame 8):

| Layer | Composed | Evidence |
|-------|----------|----------|
| bg0 | 1 | the first screen differs from the BG0-masked backdrop |
| vdc | 0 | the VDC-A and VDC-B frames equal the backdrop |
| rainbow | 0 | the RAINBOW frame equals the backdrop |

The typed record:

```text
preflight=capability
first-screen=king-bg0
first-screen-composed=1
capability=bg0=1 vdc=0 rainbow=0
renderer=king-bg0
gate=pass
```

`gate=pass` and `renderer=king-bg0`: the renderer composes the authored first
screen, so the screen attempt proceeds to 23-02. Zero retail runs were spent
and no authority record was extended.
