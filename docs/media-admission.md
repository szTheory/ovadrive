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

## Drive, FIFO and KING DMA

**Status:** implemented by Phase 19 plan 19-02.

The machine's CD drive serves the MEDIA-03 subset with the pinned reference's
exact CDB lengths, response lengths and sense. The drive is a closed tray with
a borrowed `struct pcfx_disc_view`; the host opens the image, and the machine
never calls `fopen`.

### SCSI subset

| Opcode | Command | Response |
|--------|---------|----------|
| `0x00` | TEST UNIT READY | GOOD with a disc; `0x02`/`0x0B` without. |
| `0x03` | REQUEST SENSE | 18 bytes: `[0]=0x70`, `[2]=key`, `[7]=0x0A`, `[12]=ASC`, `[13]=ASCQ`, `[14]=FRU`. Clears the pending sense. |
| `0x12` | INQUIRY | `min(alloc, 0x24)` bytes; peripheral `0x05`, removable `0x80`, ANSI `0x02`, additional length `0x1F`, vendor `NEC`, product `CD-ROM DRIVE:FX`, revision `1.0`. |
| `0x44` | READ HEADER | 8 bytes: `[0]=mode`, `[4..7]=LBA` (or BCD MSF when `cdb[1] & 2`). An LBA at or past the leadout is `0x05`/`0x22`. |
| `0x08` | READ(6) | One sector per unit; `sc==0` means 256. |
| `0x28` | READ(10) | `sc==0` means 0; `sc==0` at the leadout is `0x03`/`0x16`. |
| `0x43` | READ TOC | `4 + 8*(tracks+1)` bytes, capped by `alloc`; `[0..1]=length-2`, `[2]=first`, `[3]=last`; MSF bit `cdb[1] & 2`. Invalid parameters are `0x05`/`0x22`. |
| `0x0B` | SEEK(6) | GOOD; at or past the leadout is `0x05`/`0x25`. |
| `0x2B` | SEEK(10) | GOOD; same refusal. |
| `0x1B` | START/STOP UNIT | GOOD (a no-op). |
| `0x1E` | PREVENT/ALLOW | `0x05`/`0x27`. |
| `0x1A` | MODE SENSE(6) | Header, block descriptor and pages `0x00`, `0x3F`, `0x28`, `0x29`, `0x2A`, `0x2B`, `0x0E`. An unsupported page or PC is `0x05`/`0x22`. |

Any other opcode is `0x05`/`0x20`. The CDB length is the reference's
`RequiredCDBLen` group length, so the drive collects exactly the bytes it will
dispatch; a short block never dispatches.

READ counts are capped by the logical leadout (`sector_count -
index01_file_sector`), and a read past the leadout reports `0x05`/`0x25` and
serves no bytes, including a zero-count READ(10). A zero-count READ(10) exactly
at the leadout is the reference's `0x03`/`0x16` medium error. SEEK and READ
HEADER use the same logical leadout, so a cue with a two-second pregap is not
mistaken for its physical file length. The FIFO is one 2048-byte sector and is
never allocated per command.

### KING DMA and interrupts

- Registers `0x09` (address, `0x3FFFF`), `0x0A` (size, `0x3FFFE`) and `0x0B`
  (start and interrupt acknowledge).
- A low-half `0x0B` write with the start bit drains up to the programmed size
  into `king_memory[king_page_setting & 1][address & 0x3FFFF]` as the
  reference's little-endian halfword (`latch | (byte << 8)`). The address moves
  one halfword and wraps its low 17 bits; the size drops by two and raises the
  DMA interrupt at zero.
- The drained bytes are the SCSI DATA_IN response: the response cursor advances
  with the FIFO, a sector boundary refills the next sector, and the end of a
  READ advances to STATUS/MESSAGE_IN exactly as the PIO path does. A
  multi-sector READ can therefore be served entirely by DMA.
- **Deviation, recorded:** the phase binds the DMA start to a `0x0B` low-half
  write with the start bit, per MEDIA-03. The verified reference starts a send
  on a `0x05` low-half write and a receive on a `0x07` write under mode bit 1;
  it uses `0x0B` for the status bits and the interrupt acknowledge. The
  authored loader and the witnesses use the `0x0B` start.
- **Deviation, recorded:** status bit 1 is taken from the written value, but an
  accepted start also forces it so the authored loader's start-only write arms
  the `0x600` report. A `0x0B` read returns and clears only the interrupt; it
  leaves status bit 1 as the reference does, so a guest that arms bit 1 once
  keeps it across acknowledges.
- An accepted start clears the interrupt before the drain, so a stale interrupt
  never survives a new start.
- Per-source acknowledgement: the drive interrupt clears at the `0x07` read and
  the DMA interrupt at the `0x0B` read. The `0x600` KING status read is a
  status read and clears neither.

`0x600` status bits: `0x0400` ADPCM, `0x0800` raster line, `0x1000`
sub-channel, `0x2000` DMA interrupt (when DMA status bit 1 is armed), `0x4000`
drive interrupt. The DMA and drive bits use the reference's `else if`, so when
both are pending the read reports only `0x2000`. The drive and DMA state are
per machine instance and reset to zero.

`dma-trigger=pending-trace`, covered by the `trace-unavailable` deviation
below. The `0x05`/`0x07` triggers are added only if a private trace names them;
until then the `0x0B` start is the only path.

## Authored OVABOOT1 boot

**Status:** implemented by Phase 19 plan 19-03.

`tools/make-ovaboot1.c` generates a deterministic raw 2352 image with a valid
EDC and the boot header above, plus the `OVABOOT1` container: an 8-byte magic,
a 32-bit LE loader size (1048576) and a 32-bit LE image size, then the 1 MiB
loader ROM and the image. The image and the container are written into scratch
and never committed.

`ovadrive_media_open_ovb` validates the magic and every length, then sets the
disc view to the container image: `image_offset = 16 + loader_size`,
`sector_count = image_size / 2352`, `mode = 1` and `index01_file_sector = 0`.
The loader runs from ROM and reaches the drive only through the KING ports:
TEST UNIT READY, READ HEADER, then one READ(6) plus one `0x0B` DMA start per
sector for LBA 0, 1 and 2. Each sector lands in its own KING window, clear of
the BG0 BAT and CG bases, so the boot magic and header fields are verified
before the shared BG0 draw sequence reaches the 512x480 first scene.

The hard gate: two cold boots agree on `next_lba`, `remaining_sectors`,
`fifo_position`, `fifo_length`, `sectors_served`, the KING bytes and the frame;
a drive-removal run differs and keeps the `0x02`/`0x0B` sense; a `MODE1/2048`
cue is refused with `disc-mode-2048`; the no-disc set stays green.

## Private trace status

`trace-unavailable`. The qualified BIOS and the pinned reference are available,
and the bounded private run was attempted with the authored `OVABOOT1` disc
(900 frames, non-interactive). The BIOS presents an interactive menu: the first
non-black frame is frame 21, and the run issues only the CD-in POST burst
(`0x00`, `0x43` alloc 4, `0x43` MSF alloc 12, `0x44` alloc 8, `0x03` alloc 18)
followed by a `0x1E`/`0x03`/`0x00` retry loop. It never issues READ(6) or
READ(10), so the load/entry addresses and the full READ sequence cannot be
observed without interactive selection. Only opcode numbers, counts and
outcomes were recorded; no firmware bytes, paths, hashes, frames or per-title
rows. The public authored-loader proof is independent and stays green.

A second bounded attempt added scripted pad input to the private headless
reference host: a single button held from frame 120 to 220, and separately all
buttons held from frame 100 to 300, across 600 frames. Every run was
frame-identical to the no-input run (`first_nonblack=8`, the same non-black
counts through frame 480), so the scripted input did not reach the menu. First
blocker: the headless host's synthetic pad path does not change the BIOS menu
frame; the menu selection is not accepted through it. No READ(6)/READ(10) was
observed and no load/entry address was reached. The `trace-unavailable`
deviation stands; one interactive controller action on a real host is the
remaining route. Counts and outcomes only; no bytes or paths were recorded.
