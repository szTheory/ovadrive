# Media Admission

**Status:** implemented by Phase 19 plan 19-01.

This document records the disc-admission contract: which `.cue` files are
admitted, which are refused and with which typed token, how a logical LBA maps
to raw bytes, and where the boot header lives. It is the reference every later
consumer of the media path (SCSI, FIFO, authored boot, retail probe) reads
through.

## What this establishes

- One `.cue/.bin` pair is admitted as a raw-2352 image.
- One function, `pcfx_disc_read_logical_sector(lba, out2048)`, maps a 0-based
  logical LBA to its 2048 user bytes.
- Every refusal is a typed, path-free token. No refusal contains a `/`, a host
  path, a digest, a firmware byte or a guest value.
- The parser is bounded, path-contained, open-once and sanitizer-clean.

## What this does not claim

- No ISO-9660 filesystem and no directory traversal.
- No retail media, no audio track playback, no multi-track cue.
- No firmware admission (that is the core's BIOS path, not this module).
- No EDC/ECC validation in the boundary; the reference validates raw sectors at
  read time (see "EDC rule").
- No concurrent loads. The parser is called once per load on one
  adapter-owned descriptor (see "Limits").

## The one sector boundary

`src/pcfx_disc.c` exposes two calls:

```c
bool pcfx_disc_open_cue(const char *cue_path,
                        struct pcfx_disc_view *view,
                        enum pcfx_disc_refusal *reason);
bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE]);
```

`src/ovadrive_media.c` wraps the parser for a host adapter: it owns the open
descriptor and refuses any path that is not a `.cue`. The machine borrows the
`struct pcfx_disc_view`; it never opens a file.

The view records the host-owned `fd`, the image size, the image offset (zero
for a plain single-track cue), the physical `sector_count`, the cue's
`INDEX 01` file sector, the raw mode and `present`. All zero, with `fd == -1`,
is "no disc".

## Accepted cue subset

The parser admits exactly one track with one index:

```cue
FILE "disc.bin" BINARY
TRACK 01 MODE1/2352
INDEX 01 00:00:00
```

- `FILE <token> BINARY` exactly once. The token may be quoted
  (`FILE "disc.bin" BINARY`, the standard form) or unquoted (`FILE disc.bin
  BINARY`). Both forms get the same containment rules.
- `TRACK 01 MODE1/2352` or `TRACK 01 MODE2/2352` exactly once.
- `INDEX 01 mm:ss:ff` exactly once.
- Blank lines are ignored.
- Every other directive, line or token shape is refused.

### FILE containment

The `.bin` token is a single path component resolved under the cue's own
directory. The parser refuses, before building any path:

- an absolute prefix (`/`),
- a `..` component,
- a path separator (`/` or `\`),
- a drive colon (`:`),
- a wildcard (`*`, `?`, `[`, `]`),
- an empty token.

After resolution it refuses a symlink and any non-regular file, then opens the
file once with `O_NONBLOCK` (and `O_NOFOLLOW` where available) and confirms with
`fstat` that the opened object is a regular file of positive size and a whole
multiple of 2352 bytes.

## Refusal tokens

`pcfx_disc_refusal_token` maps each refusal to a stable token. No token contains
a `/`.

| Token | Meaning |
|-------|---------|
| `missing` | The `.cue` itself is absent. |
| `unreadable` | The `.cue` could not be read or fstat'd. |
| `not-regular` | The `.cue` is not a regular file. |
| `disc-oversized` | The `.cue` is larger than 64 KiB, or the image larger than 2^32 sectors. |
| `disc-empty` | The `.cue` is empty, or the `.bin` is empty. |
| `disc-malformed` | A missing/doubled FILE or TRACK, a bad MSF, or an unknown directive. |
| `disc-line` | A cue line is longer than 512 bytes. |
| `disc-token` | A cue token is longer than 256 bytes. |
| `disc-mode` | An unrecognised track mode. |
| `disc-mode-2048` | `MODE1/2048` or `MODE2/2048`. |
| `disc-mode-2336` | `MODE2/2336`. |
| `disc-mode-2324` | `MODE2/2324`. |
| `disc-mode-audio` | `AUDIO`. |
| `disc-multitrack` | A second `TRACK` line. |
| `disc-no-index` | No `INDEX 01` line. |
| `disc-form2` | A Mode 2 sector whose raw offset 18 bit 5 is set. |
| `disc-mode-mismatch` | The image's raw mode byte at offset 15 differs from the track mode. |
| `disc-path` | An unsafe `FILE` token (absolute, `..`, separator, wildcard, colon, empty). |
| `disc-symlink` | The resolved `.bin` is a symlink. |
| `disc-bin-missing` | The resolved `.bin` is absent. |
| `disc-bin-unreadable` | The resolved `.bin` could not be opened or read. |
| `disc-bin-not-regular` | The resolved `.bin` is not a regular file. |
| `disc-not-2352-multiple` | The image size is not a multiple of 2352. |
| `disc-not-cue` | The adapter was given a path that is not a `.cue`. |
| `disc-null` | A null argument. |

## Pregap and user-data offsets

- A logical LBA 0 is MSF `00:02:00`; the 150-sector pregap is implicit.
- The cue's `INDEX 01` is a **file offset**, not a logical LBA. The parser
  computes `index01_file_sector` from the MSF and the boundary maps
  `file_sector = index01_file_sector + lba`. The 150 is never added twice.
  - `INDEX 01 00:00:00` gives `index01_file_sector = 0`.
  - `INDEX 01 00:02:00` gives `index01_file_sector = 150`.
- User data is at raw offset **16** for Mode 1 and raw offset **24** for Mode 2
  Form 1.
- The raw mode byte is at offset **15**. The boundary refuses a sector whose
  mode byte differs from the admitted track mode.
- The Mode 2 Form 2 bit is raw offset **18** bit **5**. The boundary checks it
  **only when the track mode is 2**, so a Mode 1 user byte 2 with bit 5 set is
  ordinary user data and is accepted. (The boot magic itself has `-` at user
  byte 2, whose bit 5 is set.)
- Arithmetic is checked: `file_sector <= (image_size - 2352) / 2352` and
  `offset <= image_size - 2352`; the boundary `pread`s exactly 2352 bytes per
  sector from the one open descriptor. The whole image is never loaded.

## Boot header

The boot header occupies the user data of LBA 0 and LBA 1. Its magic is:

```
LBA 0 user +0x00: "PC-FX:Hu_CD-ROM " (16 bytes, trailing space)
```

The load parameters are 32-bit little-endian fields in LBA 1's user data. For a
bootable disc the values fit in 24 bits, which is why the requirement calls them
"24-bit"; the field width on the wire is 32 bits.

| User offset | Width | Field |
|-------------|-------|-------|
| `+32` | 32-bit LE | First boot-code sector (default 2). |
| `+36` | 32-bit LE | Boot-code sector count. |
| `+40` | 32-bit LE | Program load offset (default `0x8000`). |
| `+44` | 32-bit LE | Program entry point (default `0x8000`). |

Boot code begins at LBA 2. The parser does not interpret these fields; the
authored-boot plan does.

## EDC rule

A raw sector carries a 4-byte EDC: at offset 2064 for Mode 1 and offset 2072 for
Mode 2. The reference rejects a zero-filled sector whose EDC does not match the
CRC over the preceding bytes (polynomial `0x8001801B`). The admission boundary
does not validate EDC; it is a read-time reference concern. The authored-image
generator must compute a valid EDC.

## Limits

- One track, one mode, one index. Multi-track and audio cues are refused.
- The `.cue` is bounded to 64 KiB, a line to 512 bytes and a token to 256 bytes.
- The image must be a regular file whose size is a positive multiple of 2352.
- The parser is single-threaded and called once per load. Two simultaneous loads
  on one adapter are not a supported contract; the descriptor is owned by one
  adapter instance and closed on unload. If concurrent loads are needed later,
  add per-instance descriptors and re-run the ASan/UBSan matrix.
- No firmware bytes, firmware paths, media images or captures appear in this
  document or in any admission output.
