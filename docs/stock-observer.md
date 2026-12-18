# Stock observer

The tracked stock observer records a derived-only description of the first
completed frame after the video encoder enables KING BG0 during a stock cold
boot. It links the same portable C machine as the shipped core and the authored
witnesses.

## Purpose

The record is derived-only evidence about that first frame. It is not hardware
evidence: every gate, tile and palette rule it exercises follows a pinned
reference. Its "window" is the seam's composed frame, not the console's display
window, because the compositor ignores the VDC display-window registers. The
observer renders nothing the machine does not already compose, mutates no guest
state and adds no dependency.

## Procedure

Build from the checkout root with the three machine sources:

```sh
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c \
    tools/stock-observer.c -o /path/to/local/stock-observer
```

Run it with the caller's expected digest, a record path and the firmware:

`stock-observer --expected-sha256 HEX --record .local/PATH [--bg0-masked] FIRMWARE`

`--expected-sha256` is mandatory: exactly 64 lowercase hexadecimal digits. The
tracked source embeds no default digest and refuses a missing or malformed one
before it reads any firmware. `--record` must resolve under `<cwd>/.local/`; the
observer refuses a path outside it before admission and never prints the path.
`--bg0-masked` sets the host-only BG0 ablation and is the mutation mode.

The harness computes the digest, builds the observer and runs the reproduction
and refusal cases:

```sh
OVADRIVE_QUALIFIED_BIOS=/path/to/bios sh tests/stock_observer.sh <cc> <clang> <scratch>
```

## Record

The record is plain key=value lines in this order:

```text
bg0_enabled=
bg0_draw_priority_nonzero=
bg0_microprogram_enabled=
bg0_mode_is_16m_linear=
bg0_size_valid=
bg0_vce_priority_visible=
bg0_simple_eligible=
nonuniform_pixels=
frame_equals_backdrop=
masked_frame_equals_backdrop=
frame_width=
frame_height=
non_black_pixels=
```

The first ten keys keep the v0.3 order. `frame_width` and `frame_height` carry
the seam's dimensions, and `non_black_pixels` counts pixels not equal to
`0x00000000`. `nonuniform_pixels` counts pixels differing from the masked-run
backdrop `masked[0]`, the first pixel of the separate BG0-masked cold boot. Both
counts cover `view.pixel_count` (512 x 480 = 245760 for the current seam).
`frame_equals_backdrop` is 1 exactly when `nonuniform_pixels` is 0, and
`masked_frame_equals_backdrop` is 1 when the masked frame is uniform.

## Limits

The observer is reference-derived, not hardware-verified. The compositor ignores
the VDC display-window registers, so "in-window" means the seam's composed
frame. The guest cannot read the frame block. The observer does not render,
mutate guest state or add a dependency.

## Skip

With `OVADRIVE_QUALIFIED_BIOS` unset the harness prints
`outcome=skipped reason=no-qualified-bios`, exits 6 and prints the path nowhere.
The gate prints `stock-observer=skipped` for that status and
`stock-observer=passed` only on exit 0, so a skip stays distinguishable from a
pass.

| Status | Meaning |
| --- | --- |
| 0 | recorded |
| 1 | refused |
| 2 | host error |
| 3 | guest stop |
| 4 | budget |
| 5 | blocked |
| 6 | skipped |

## Reproduction

Run two separate observer processes into two separate record files and compare
the records byte for byte. Each process performs its own unmasked and masked
cold resets, and the record carries no path, digest or host-dependent value, so
a byte diff is the strongest agreement check. Re-running into the same record
path is deterministic and leaves the bytes unchanged.

`--bg0-masked` must produce a record that differs from the stock record, with
`nonuniform_pixels=0`, `frame_equals_backdrop=1` and `bg0_simple_eligible=1`.
Because the masked primary equals its own masked backdrop, the masked run ends
with `outcome=blocked reason=bg0-still-uniform` and exit 5. That is a
mutation-mode outcome, not a stock failure. The unmasked stock run ends with
`outcome=recorded` and exit 0.

## Privacy

Records and raw frames stay under `.local/`. The record carries no digest, path,
register word, palette word, pixel word or hash, and nothing derived from
firmware enters the tracked tree.
