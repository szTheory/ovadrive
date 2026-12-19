# Content contract and firmware digest policy

This document records the frontend content contract and the firmware digest
policy that Phase 19d will implement. It describes the future migration, not
the current core: the shipped code still returns `need_fullpath = false` and
`block_extract = false` at `src/ovadrive_libretro.c:345-346`. Changing those
flags or the `.info` template before Phase 19d would break the installed-package
smoke, so this phase records the contract only.

## Content contract

The migrated core will advertise:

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

## Internal game->data route

The direct ABI tests keep an in-memory route even after the migration. A
`retro_load_game` call with a valid path and `data == NULL` is the frontend
route; a non-NULL `data` is the in-memory test route. The retained route is
what lets the witnesses load an authored fixture without a frontend:

- `src/ovadrive_libretro.c:486-548` — `load_diagnostic` and `load_seam` read
  `game->data` and copy or admit it.
- `src/ovadrive_libretro.c:554` — `retro_load_game` rejects a NULL `data` span
  today; the migration keeps the non-NULL `data` branch valid.
- `src/ovadrive_libretro.c:569-578` — routing is by content bytes, never by the
  path.

## Migration sites

Phase 19d changes these sites. File and line numbers are from the current tree.

| Site | Current behavior | Phase 19d change |
|------|------------------|------------------|
| `src/ovadrive_libretro.c:345-346` | `retro_get_system_info` sets `need_fullpath = false` and `block_extract = false`. | Advertise `need_fullpath = true` and `block_extract = true`. |
| `src/ovadrive_libretro.c:486-548` | `load_diagnostic` and `load_seam` read `game->data`. | Add the path route while keeping the `game->data` route for direct ABI tests. |
| `src/ovadrive_libretro.c:554` | `retro_load_game` rejects a NULL `data` span. | Accept a valid path with a NULL data span on the frontend route. |
| `src/ovadrive_libretro.c:569-578` | Routing is by content bytes, never the path. | Route the frontend path to the media loader; keep byte routing for the test route. |
| `tests/libretro_witness.c:298` | Loads through the `{NULL, track, size, NULL}` route. | Keep the direct `game->data` route valid. |
| `tests/libretro_witness.c:317` | Asserts `!need_fullpath`. | Assert `need_fullpath` and the retained test route. |
| `tests/installed_preview.c:295` | Asserts `!need_fullpath && !block_extract`. | Assert the new true/true values and the `.info` metadata. |
| `src/ovadrive_libretro.c:344` | `info->valid_extensions = "ovd|ovm"`. | Add the media extensions to the core's advertised set. |
| `tests/libretro_witness.c:315-316` | Asserts `valid_extensions == "ovd|ovm"`. | Assert the migrated extension set. |
| `tests/installed_preview.c:273` | Expects `supported_extensions = "ovd|ovm"`; compared to the core's `valid_extensions` at `tests/installed_preview.c:294`. | Update the expected `.info` value and the core comparison together. |
| `packaging/ovadrive_libretro.info.in` | Lists `supported_extensions = "ovd\|ovm"`; the `.info` key is `needs_fullpath` and there is no `block_extract` key. | Add the media extensions and the `needs_fullpath` value; no `block_extract` key exists to change. |

## Firmware digest policy

The shipped core will accept only a user-supplied qualified BIOS. The policy
is:

- Exact size: 1 MiB, `1048576` bytes (`PCFX_ROM_SIZE` is
  `UINT32_C(0x00100000)` at `src/pcfx_machine.h:10`).
- Identity: SHA-256
  `4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417`,
  the published Mednafen PC-FX v1.00 value already carried by
  `tools/firmware-runner.c:16-21`.
- Typed, path-free refusals: `missing`, `unreadable`, `not-regular`,
  `oversized`, `short` and `wrong-identity`
  (`tools/firmware-runner.c:144-190`).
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

This is a contract document. The current code still returns the false values
and the current `.info` template is unchanged; the document does not claim the
migration has happened. It carries no firmware byte, firmware path, private
path, retail media, frame or capture. Only plain Markdown and the published
digest constant above appear here.
