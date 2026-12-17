# Ovadrive PC-FX Preview

This Linux x86-64 preview packages Ovadrive's original PC-FX diagnostic as a
libretro core, matching core metadata and one authored `diagnostic.ovd` file.
The relocated package smoke checks the installed ABI, metadata, fixture,
input-dependent frame callbacks, stereo PCM callbacks, malformed-media
refusal and teardown. It does not run a frontend or establish that video or
audio is presented by one.

## Verify and extract

Download `ovadrive-preview-linux-x86_64.tar.gz` and its adjacent
`ovadrive-preview-linux-x86_64.tar.gz.sha256` file. In the download directory,
verify the archive with:

```sh
sha256sum -c ovadrive-preview-linux-x86_64.tar.gz.sha256
mkdir -p ovadrive-preview
tar -xzf ovadrive-preview-linux-x86_64.tar.gz -C ovadrive-preview
```

The archive contains exactly the core, its `.info` metadata, the original
diagnostic, this guide, the project Apache-2.0 license, and the separate
libretro header MIT notice. Place `ovadrive_libretro.info` in RetroArch's
configured core-info directory. The diagnostic requires no firmware, retail
disc, save data or network access.

## Isolated RetroArch launch

Use a dedicated RetroArch configuration for this check. Set
`libretro_info_path` there to the directory containing the extracted
`ovadrive_libretro.info`, then launch with explicit quoted paths:

```sh
retroarch --config "/absolute/path/preview.cfg" \
  -L "/absolute/path/ovadrive-preview/ovadrive_libretro.so" \
  "/absolute/path/ovadrive-preview/diagnostic.ovd"
```

The expected diagnostic begins with a black backdrop. Press port-0 A to change
the backdrop to a dim gray. The core emits a 32 by 24 XRGB8888 frame and a
stereo square-wave packet at 48 kHz through libretro callbacks. Use the
frontend's normal quit action to exit.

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

The original diagnostic fixture is authored for Ovadrive and distributed under
Apache-2.0 with the project source. `LIBRETRO-MIT.txt` contains the complete
copyright and MIT license notice from the pinned `libretro.h` API header.

The automated smoke observes the exact extracted module and metadata and
confirms software callbacks and ABI teardown. Separately, CI loads the packaged
core in a headless RetroArch with dummy display and audio drivers and judges
its recording. ES-DE dispatch and core selection, presented video, audible
sound and quit from the frontend have not been observed and remain pending. Steam Deck launch and
core selection, physical controls, presented video, audible sound and quit are
also pending. The callback checks are not claims of frontend presentation or
physical-device behavior.
