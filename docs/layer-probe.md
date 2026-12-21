# Layer probe

The layer probe separates two questions the earlier first-event probe ran
together: *which layer wrote non-uniform retained VRAM first*, and *which layer
is actually visible first*. It cold-boots two machines in lockstep from the same
media, masks only the host-side KING BG0 layer on the second, and names the
visible layer from the first frame where the two composed frames differ. The
retained-VRAM layer is recorded separately as an upper bound and never drives a
renderer decision. The record is derived-only evidence: counts, layer names,
frame numbers, booleans, attempts and PCs, never a path, pixel, palette word,
digest or firmware-derived frame.

## Procedure

Build from the checkout root with the machine and media sources:

```sh
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_disc.c \
    src/ovadrive_media.c src/ovadrive_sha256.c \
    tools/video-probe.c -o /path/outside/the/tree/video-probe
```

The public authored proof runs through the harness, which generates the
`OVABOOT1` container into scratch and needs no firmware:

```sh
sh tests/video_probe.sh <cc> <clang> <scratch>
```

The private stock-BIOS probe runs under the maintainer's standing bounded-run
approval. `OVADRIVE_QUALIFIED_BIOS` must name the qualified 1 MiB BIOS; the tool
admits it by identity and prints only a typed refusal when it cannot. Run each
case twice into two scratch records and compare them byte for byte:

```sh
video-probe --layer-run "$OVADRIVE_QUALIFIED_BIOS" 200000000 120000
video-probe --layer-run "$OVADRIVE_QUALIFIED_BIOS" 200000000 120000 --disc <authored cue>
```

`ATTEMPTS` and `MS` are upper bounds only. The mode stops deterministically once
the frame-300 sample is taken, so `attempts=` is host-independent and two runs
agree byte for byte. The authored cue is the `OVABOOT1` generator's `.cue`; its
image and any private captures stay outside the tracked tree.

## Record

A single run prints these lines in order. The harness's combined record prefixes
`runs=2` and `agree=1` to the first run's lines after `cmp -s` succeeds.

```text
runs=2
agree=1
probe=layer
media=absent|present|authored-ovb
first_visible_frame=<counter>|none
visible_layer=king-bg0|none|mixed
vram_first_nonuniform_layer=<layer>|none
frame=8 nonblack=<count> distinct_capped=<count> differs_from_masked=<0|1> stable=<0|1>
frame=60 nonblack=<count> distinct_capped=<count> differs_from_masked=<0|1> stable=<0|1>
frame=120 nonblack=<count> distinct_capped=<count> differs_from_masked=<0|1> stable=<0|1>
frame=300 nonblack=<count> distinct_capped=<count> differs_from_masked=<0|1> stable=<0|1>
counts=<layer>=<nonzero>/<distinct> ...
layers=<layer>=<0|1> ...
bram=blank|written bram_written=<0|1> bram_outcome=accepted|rejected|not-applicable
outcome=reached
attempts=<count>
```

`nonblack` counts pixels not equal to `0x00000000`; `distinct_capped` counts
distinct XRGB8888 words up to 64; `differs_from_masked` is the pixel-for-pixel
comparison against the BG0-masked machine; `stable` is the consecutive-frame
predicate on the unmasked machine. `first_visible_frame` is the first completed
frame where the two machines differ. `visible_layer` is `king-bg0` when that
frame's masked frame is one colour, `mixed` when it is not, and `none` when the
frames never differ. `vram_first_nonuniform_layer` is the retained-VRAM upper
bound, not the visible layer. `bram=blank` and `bram_written=0` agree when the
guest never wrote BRAM; `bram=written` replaces it once `bram_written=1`, so the
two fields cannot contradict each other. `bram_outcome=accepted` means the
blank-BRAM run reached the frame-300 sample with no guest stop; it does not
identify the screen. `not-applicable` is the authored-loader case, which has no
BIOS.

## Derived result

The private qualified-BIOS probe was run twice with and twice without the
authored cue. Each pair is byte-identical. The with-disc record differs from the
no-disc record only in `media` and `attempts`; every frame, VRAM and BRAM line is
identical.

No disc:

```text
runs=2
agree=1
probe=layer
media=absent
first_visible_frame=3
visible_layer=king-bg0
vram_first_nonuniform_layer=vdc-b
frame=8 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=60 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=120 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=300 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
counts=vdc-a=256/0 vdc-b=6153/2057 bg0=2024/2022 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=44000/43988
layers=vdc-a=1 vdc-b=1 bg0=1 bg1=0 bg2=0 bg3=0 rainbow=1
bram=blank bram_written=0 bram_outcome=accepted
outcome=reached
attempts=47365534
```

With the authored cue:

```text
runs=2
agree=1
probe=layer
media=present
first_visible_frame=3
visible_layer=king-bg0
vram_first_nonuniform_layer=vdc-b
frame=8 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=60 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=120 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
frame=300 nonblack=245760 distinct_capped=64 differs_from_masked=1 stable=1
counts=vdc-a=256/0 vdc-b=6153/2057 bg0=2024/2022 bg1=0/0 bg2=0/0 bg3=0/0 rainbow=44000/43988
layers=vdc-a=1 vdc-b=1 bg0=1 bg1=0 bg2=0 bg3=0 rainbow=1
bram=blank bram_written=0 bram_outcome=accepted
outcome=reached
attempts=47376600
```

The public authored container proves the same attribution without any firmware:
`visible_layer=king-bg0`, frames 8/60/120/300 differ from the BG0-masked
backdrop, and two runs agree. The pinned reference with the same authored cue
reports its first non-black frame at 8; with BG0 ablated it moves to 21; with
RAINBOW ablated it stays at 8 with a zero decode count. The visible layer is
KING BG0 in every case.

## Renderer decision

The visible first layer is **KING BG0**. The renderer path records that result
and defers VDC work to v0.6. No BG1-3 rendering is added, and RAINBOW is never
decoded. The retained-VRAM counts (`vdc-b`, `rainbow`) are an upper bound only:
they say a layer wrote non-uniform memory, not that it reached the frame.

The Phase 23 pre-flight ([screen-preflight.md](screen-preflight.md)) re-checks
this decision on the authored fixtures before any retail run. It records the
composed matrix and emits `renderer=king-bg0` with `gate=pass`; if the retail
guest later enables VDC or RAINBOW and the frame stays a backdrop, the pre-flight
contract names a `renderer-vdc` or `renderer-rainbow` blocker. VDC and RAINBOW
composition stay deferred; the pre-flight changes no renderer code.

## Pacing note

The project machine's first visible frame is 3; the reference's first non-black
frame is 8. The indices are not directly comparable: the project drains DMA
immediately and composes at its own line-0 wrap, while the reference paces a
sector per transfer rate and counts host callbacks. The layer agrees, so the
record keeps both numbers and does not force the frame indices to match.

## Retained-VRAM upper bound

`vram_first_nonuniform_layer=vdc-b` is the first layer whose retained VRAM
became non-uniform, gated only by the display-enable bits. It does not consult
the active display window or the compositor. The BG0-masked frame is one
backdrop colour at all four samples (`differs_from_masked=1` is the unmasked
frame differing from that backdrop), so the visible layer is KING BG0. The
upper bound must not be used to justify VDC, BG1-3 or RAINBOW work.

## Limits

- `menu-input-unproven`. The BIOS scans both pad ports heavily (2,991 scan
  starts and 1,795/1,794 low reads per port in 300 frames), but no tested button
  changed the menu frame with the authored disc. The public machine port witness
  and the diagnostic fixture prove the pad path independently; the menu's input
  acceptance is tested in Phase 20 with retail media.
- The record is derived-only evidence, not hardware evidence. Every gate, layer
  and count follows the pinned reference and the project machine.
- The seam composes only the backdrop and KING BG0. VDC or RAINBOW content
  cannot be named from the composed output, which is why the visible-layer
  comparison uses the BG0 mask.
- `bram_outcome=accepted` records that the blank-BRAM run reached the frame-300
  sample with no guest stop. It does not claim the screen's identity.

## Skip

The public authored case needs no firmware and always runs. The private probe is
manual: with `OVADRIVE_QUALIFIED_BIOS` unset or not naming a qualified 1 MiB
BIOS, do not run it and claim no private record; the public authored case remains
the probe's proof. An absent BIOS is a precondition failure, not a tool status,
and prints no record.

## Reproduction

Run two separate probe processes into two separate record files and compare them
byte for byte. Each process performs its own pair of cold boots, and the record
carries no path, digest or host-dependent value, so a byte diff is the strongest
agreement check. `attempts=` is deterministic because the mode stops at the
frame-300 sample rather than on the runtime or attempt cap.

## Privacy

The tracked record and this document carry no path, digest, pixel, palette word
or firmware-derived frame. PPMs, raw frames, the BIOS and the disc image stay in
ignored local storage. The probe prints no media or firmware path.
