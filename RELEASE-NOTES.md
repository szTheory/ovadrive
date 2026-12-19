# Ovadrive v0.4 — preview package 0.1.1

This is the v0.4 source milestone. The downloadable preview package reports
version 0.1.1; the milestone and the package version are separate numbers.

This package contains authored content only: the original Ovadrive diagnostic
fixture, an authored 512 by 480 seam fixture and its wrong-palette control.
No firmware, retail disc, save data or network access is required, and no
firmware-derived imagery, video, palette or VRAM dump is included.

## Verify the download

Download `ovadrive-preview-linux-x86_64.tar.gz` and its adjacent
`ovadrive-preview-linux-x86_64.tar.gz.sha256`, then run:

    sha256sum -c ovadrive-preview-linux-x86_64.tar.gz.sha256

The archive contains exactly eight regular files. The adjacent
`.evidence.txt` file records the tested revision, archive digest, runner
environment and verified scope. Extract the archive and follow `README.md`
for the launch and verification steps.

## What was tested

- The canonical source gate on Linux, macOS and Windows.
- The exact installed package smoke on Linux x86-64.
- The packaged core in a headless RetroArch with dummy display and audio
  drivers: the authored 512x480 seam recording, its wrong-palette control,
  and the authored diagnostic with a press and release of A.

## What this release does not claim

Presented video, audible sound, frontend launch and quit, Steam Deck launch
and physical controls have not been observed. This is a source and package
milestone, not a playable or real-hardware claim.
