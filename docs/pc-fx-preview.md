# Ovadrive PC-FX Preview

This Linux x86-64 preview packages Ovadrive's original PC-FX diagnostic and an
authored 512 by 480 seam fixture as a libretro core, with matching core
metadata and three authored fixtures: `diagnostic.ovd`, `seam.ovm` and its
wrong-palette control `seam-control.ovm`. The relocated package smoke checks
the installed ABI, metadata, all three fixtures, input-dependent frame
callbacks, stereo PCM callbacks, malformed-media refusal and teardown. It does
not run a frontend or establish that video or audio is presented by one.

## Verify and extract

Download `ovadrive-preview-<version>-linux-x86_64.tar.gz`, where `<version>` is
the package version the archive carries, and its adjacent
`ovadrive-preview-<version>-linux-x86_64.tar.gz.sha256` file. In the download
directory, verify the archive with:

```sh
archive=$(ls ovadrive-preview-*-linux-x86_64.tar.gz)
sha256sum -c "$archive.sha256"
mkdir -p ovadrive-preview
tar -xzf "$archive" -C ovadrive-preview
```

The archive contains exactly eight regular files: the core
`ovadrive_libretro.so`, its `.info` metadata, `diagnostic.ovd`, `seam.ovm`,
its wrong-palette control `seam-control.ovm`, this guide, the project
Apache-2.0 license, and the separate libretro header MIT notice. Place
`ovadrive_libretro.info` in RetroArch's configured core-info directory. None
of the fixtures requires firmware, a retail disc, save data or network access.

## Isolated RetroArch launch

Use a dedicated RetroArch configuration for this check. Set
`libretro_info_path` there to the directory containing the extracted
`ovadrive_libretro.info`, then launch with explicit quoted paths:

```sh
retroarch --config "/absolute/path/preview.cfg" \
  -L "/absolute/path/ovadrive-preview/ovadrive_libretro.so" \
  "/absolute/path/ovadrive-preview/diagnostic.ovd"
```

The expected diagnostic begins with a black backdrop. Press port-0 Up to change
the backdrop to a dim gray. The core emits a 32 by 24 XRGB8888 frame and a
stereo square-wave packet at 48 kHz through libretro callbacks. Use the
frontend's normal quit action to exit.

The seam fixture uses the same dedicated configuration:

```sh
retroarch --config "/absolute/path/preview.cfg" \
  -L "/absolute/path/ovadrive-preview/ovadrive_libretro.so" \
  "/absolute/path/ovadrive-preview/seam.ovm"
```

The expected seam launch shows a 512 by 480 XRGB8888 frame built from exactly
two colours: 30,720 palette-entry-0 backdrop pixels at `0x404040` and 215,040
direct `0x808080` pixels. Seam content reports 512 by 480 as its base AV
geometry, so a recording frontend sizes its video stream for the seam rather
than for the diagnostic's 32 by 24. Each delivered frame is followed by 800
stereo PCM frames of silence at 48 kHz. The fixture loads no firmware, disc,
save or network access. `seam-control.ovm` is the shipped wrong-palette
control: it differs only in the 30,720 backdrop pixels (`0xC0C0C0`), so the
expected recording is attributable to the palette path.

For an optional ES-DE route, add a temporary custom PC-FX system entry and
select its `Ovadrive preview` RetroArch command. Keep the same dedicated
configuration and metadata directory. The command entry can use the ES-DE
RetroArch variable with the same explicit paths:

```xml
<command label="Ovadrive preview">%EMULATOR_RETROARCH% --config "/absolute/path/preview.cfg" -L "/absolute/path/ovadrive-preview/ovadrive_libretro.so" "/absolute/path/ovadrive-preview/diagnostic.ovd"</command>
```

ES-DE's [custom system configuration guide](https://docs.es-de.org/install/)
documents command tags and emulator variables. Check the effective command
and core selection in ES-DE before launching.

## Scope and provenance

The original diagnostic fixture and both seam fixtures are authored for
Ovadrive and distributed under Apache-2.0 with the project source.
`LIBRETRO-MIT.txt` contains the complete copyright and MIT license notice from
the pinned `libretro.h` API header.

The automated smoke observes the exact extracted module and metadata and
confirms software callbacks and ABI teardown. Separately, CI loads the packaged
core in a headless RetroArch with dummy display and audio drivers and judges
its recording. For the seam, that capture proves the delivered 512 by 480
geometry and the recording's colour counts; the pitch 2048 is proven by the
ABI witness, not by the recording. ES-DE dispatch and core selection, presented
video, audible sound and quit from the frontend have not been observed and
remain pending. Steam Deck launch and core selection, physical controls,
presented video, audible sound and quit are also pending. The callback checks
are not claims of frontend presentation or physical-device behavior.
