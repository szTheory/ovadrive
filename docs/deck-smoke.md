# Deck smoke receipt

The one real Steam Deck smoke of the v0.4 preview artifact. The record is
filled from Deck QA's observation. A field that has not been observed stays
`pending` and is never invented.

## Record

```text
Status: recorded
Date: 2026-12-19
Deck model / SteamOS: SteamOS 3.9.8 (Deck model pending)
Artifact: ovadrive-preview-linux-x86_64.tar.gz
Archive SHA-256: fd592790e0aeb9e18ce9f67fc04b82bc714af7aa6ee81fc917d1ef506c84c6a9 (verified by Deck QA against the exact v0.4 rehearsal archive)
Core list: pending
Launch line: RetroArch Flatpak 1.22.2, extracted ovadrive_libretro.so loaded via -L (exact command line pending)
Observed: bounded 180-frame offscreen run loaded the authored diagnostic.ovd, reported 32x24 at 60 Hz and unloaded cleanly. Visible output, audio and physical controls remain pending.
```

The `Artifact` above is the recorded 0.6.0-era name. Later releases use the
versioned name from `tools/archive-name.sh`
(`ovadrive-preview-<version>-linux-x86_64.tar.gz`); this historical receipt is
not rewritten.

## Fields

`Status` is `pending` until the Deck QA run is collected, then `recorded`.
`Date` is the date the smoke ran, not the date the archive was retrieved.
`Deck model / SteamOS` is the physical Deck model and SteamOS version the
device reports; the SteamOS version is recorded and the physical model is
still pending.
`Artifact` is the package under test, `ovadrive-preview-linux-x86_64.tar.gz`.
`Archive SHA-256` is the digest Deck QA verified against the exact v0.4
rehearsal archive; the expected v0.4 value is
`fd592790e0aeb9e18ce9f67fc04b82bc714af7aa6ee81fc917d1ef506c84c6a9` from
[docs/release-rehearsal.md](release-rehearsal.md). The value above is that
expected digest, confirmed by Deck QA, not a new observation of the file on
the Deck. `Core list` is whether RetroArch's core list shows Ovadrive after
the core and `.info` are installed. `Launch line` is the exact `retroarch -L`
command used, quoted verbatim. `Observed` is what happened: core loaded, black
screen, exit or error.

## What this does and does not prove

A `recorded` block proves one frontend launch and core selection on one
physical Deck. It is not a playability, performance, real-time or general
SteamOS claim, and one smoke does not establish controls, presented video or
audible sound beyond what `Observed` states. A `pending` field proves nothing.

## Limits

One smoke only; no playability or real-time claim. This record carries no
firmware-derived byte, frame, capture or path, and no retail media value. A
missing observation stays `pending` and is never invented.
