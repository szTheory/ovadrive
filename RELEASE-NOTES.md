# Ovadrive v0.7.0 — preview package 0.7.0

This release adds automated packaging, build provenance and verification
of the published archive before promotion. The preview package reports
version 0.7.0.

This package contains authored content only: the original Ovadrive diagnostic
fixture, an authored 512 by 480 seam fixture and its wrong-palette control.
No firmware, retail disc, save data or network access is required, and no
firmware-derived imagery, video, palette or VRAM dump is included.

## Retail disc result

The v0.6 private replay covered one authorized retail title. Its retail-shaped cue is
admitted, and the first data track is read at its absolute start. The recorded
replay axes are:

- `admission=data-read`
- `boot=returned`
- `frame=bios-menu`
- `stop=screen-not-reached`
- first blocker: `screen-predicate-absent`

`boot=returned` is the recorded replay axis: the guest returned after the BIOS
path. It is not a game boot or a play claim. The run reached a non-uniform
BIOS frame, not a stable game-owned screen, so this release claims no screen,
no input response and no play.

## Verify the download

Download `ovadrive-preview-0.7.0-linux-x86_64.tar.gz` and its adjacent
`ovadrive-preview-0.7.0-linux-x86_64.tar.gz.sha256`, then run:

    sha256sum -c ovadrive-preview-0.7.0-linux-x86_64.tar.gz.sha256

The archive contains exactly eight regular files. The adjacent
`.evidence.txt` file records the tested revision, archive digest, runner
environment and verified scope. Extract the archive and follow `README.md`
for the launch and verification steps.

## What was tested

- The canonical source gate on Linux, macOS and Windows.
- The exact installed package smoke on Linux x86-64.
- The authored mixed-mode cue matrix and its negative controls.
- The packaged core in a headless RetroArch with dummy display and audio
  drivers: the authored 512x480 seam recording, its wrong-palette control,
  and the authored diagnostic with a press and release of Up — the low-byte
  button the diagnostic renders.
- The v0.6 private replay ran twice with agreement on all five axes.

## What this release does not claim

Presented video, audible sound, frontend launch and quit, Steam Deck launch
and physical controls have not been observed. No screen, input response or
play is claimed for the retail title.
