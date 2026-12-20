# Content contract and firmware digest policy

This document records the frontend content contract and the firmware digest
policy implemented by Phase 19d. The shipped core advertises `need_fullpath =
true` and `block_extract = true`, advertises `cue|ovb|ovd|ovm` in that order,
and accepts only a user-supplied qualified BIOS. The package ships no firmware.

## Content contract

The core advertises:

- `valid_extensions = "cue|ovb|ovd|ovm"` — the same order as
  `packaging/ovadrive_libretro.info.in`'s `supported_extensions`.
- `need_fullpath = true`
- `block_extract = true`

The vendored libretro header states the guarantees
(`third_party/libretro/libretro.h:8211-8237`):

> If need_fullpath is true and retro_load_game() is called:
> retro_game_info::path is guaranteed to have a valid path, and
> retro_game_info::data and retro_game_info::size are invalid.

> If true, the frontend is not allowed to extract any archives before loading
> the real content.

Frontend effect: the core owns file access and path resolution. A `.cue`
resolves its referenced `.bin` relative to the cue file's directory, a bare
`.bin` is refused, and frontend soft-patching is disabled because the frontend
does not supply the content bytes.

## Path routes

`retro_load_game` routes a non-NULL `game->path` by extension:

| Extension | Route |
|-----------|-------|
| `.cue` | Parse the bounded cue, resolve its `.bin` from the cue's own directory, load `GET_SYSTEM_DIRECTORY/pcfx.rom`, reset with the BIOS and load the disc view. |
| `.ovb` | Open the authored `OVABOOT1` container, reset with its 1 MiB loader ROM and load the disc view. |
| `.ovd` | Read the exact 4096-byte authored diagnostic track and admit it through the same loader the data route uses. |
| `.ovm` | Read the exact 1 MiB authored seam image and admit it through the same loader the data route uses. |
| `.bin` | Refused with the typed, path-free `bare-bin` token. |
| anything else | Refused with the typed, path-free `unsupported-extension` token. |

## Internal game->data route

The direct ABI tests keep an in-memory route after the migration. A
`retro_load_game` call with a non-NULL `data` is the in-memory test route; a
NULL `data` with a valid path is the frontend route. The retained route is what
lets the witnesses load an authored fixture without a frontend:

- `src/ovadrive_libretro.c` — `load_diagnostic` and `load_seam` read
  `game->data` and copy or admit it.
- `src/ovadrive_libretro.c` — `retro_load_game` keeps the non-NULL `data`
  branch and routes it by content bytes.
- `src/ovadrive_libretro.c` — a `.ovd`/`.ovm` path reads the file and reuses
  the same loaders, so both routes share one admission path.

## Migration sites

Phase 19d implemented these sites. File and line numbers move; the values do
not.

| Site | Implemented behavior |
|------|----------------------|
| `src/ovadrive_libretro.c` `retro_get_system_info` | Advertises `cue|ovb|ovd|ovm`, `need_fullpath = true` and `block_extract = true`. |
| `src/ovadrive_libretro.c` `retro_load_game` | Adds the path route while keeping the `game->data` route for direct ABI tests. |
| `src/ovadrive_libretro.c` `retro_load_game` | Accepts a valid path with a NULL data span on the frontend route and refuses a bare `.bin`. |
| `src/ovadrive_libretro.c` `retro_reset` | Resets a `.cue`/`.ovb` session with its stored BIOS or loader ROM and reloads the disc view. |
| `tests/libretro_witness.c` | Asserts the migrated extension set, `need_fullpath`, `block_extract` and the retained data route. |
| `tests/installed_preview.c` | Asserts the migrated `.info` metadata, the firmware keys and the true/true ABI values. |
| `tests/core_media_witness.c` | Proves the path/data matrix, the BIOS refusals, the blank BRAM and the reset reload. |
| `packaging/ovadrive_libretro.info.in` | Lists `supported_extensions = "cue|ovb|ovd|ovm"`, `needs_fullpath = "true"` and the `firmware0_*` keys. There is no `block_extract` key. |

## Firmware keys

The `.info` template declares one firmware entry:

```ini
firmware_count = "1"
needs_fullpath = "true"
firmware0_desc = "PC-FX BIOS image (pcfx.rom)"
firmware0_path = "pcfx.rom"
firmware0_opt = "false"
```

`firmware0_opt = "false"` means the BIOS is required; the core refuses a load
without it. The package never ships the file.

## Firmware digest policy

The shipped core accepts only a user-supplied qualified BIOS. The policy is:

- Exact size: 1 MiB, `1048576` bytes (`PCFX_ROM_SIZE` is
  `UINT32_C(0x00100000)` at `src/pcfx_machine.h`).
- Identity: SHA-256
  `4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417`,
  the published Mednafen PC-FX v1.00 value carried by
  `src/ovadrive_libretro.c` and `tools/firmware-runner.c`.
- Typed, path-free refusals: `missing`, `unreadable`, `not-regular`,
  `oversized`, `short` and `wrong-identity`.
- The digest is a hash. Firmware bytes are never embedded, committed, packaged
  or logged; only the typed outcome is reported.

## Version axes

`VERSION` is the package version and is `0.1.1`. `RELEASE-NOTES.md` describes
the v0.4 preview package 0.1.1. The tags `v0.1` through `v0.4` are source
milestones. v0.5 is a source-only milestone: no new package ships, so `VERSION`
is not bumped and the notes and tags stay as they are.

The milestone tag is not the package version, and the package version is not
the milestone tag. The v0.4 tag labels a source milestone whose downloadable
preview package reports 0.1.1.

## Limits

This is a contract document. The migration is implemented; the document does
not claim a retail media, a private BIOS byte, a firmware path, a frame or a
capture. Only plain Markdown and the published digest constant above appear
here.
