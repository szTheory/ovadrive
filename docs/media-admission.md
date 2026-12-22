# Media Admission

**Status:** implemented by Phase 19 plan 19-01; the retail-shaped cue grammar
and the absolute data-track coordinate are implemented by Phase 21 plan 21-01,
and the absolute read, typed refusals and drive coordinate system by Phase 21
plan 21-02.

This document records the disc-admission contract: which `.cue` files are
admitted, which are refused and with which typed token, how an absolute LBA
maps to raw bytes, and where the boot header lives. It is the reference every
later consumer of the media path (SCSI, FIFO, authored boot, retail probe) reads
through.

## What this establishes

- A retail-shaped `.cue` with multiple `FILE` entries and tracks is admitted as
  a raw-2352 image, and its first data track is selected by track number.
- One checked read,
  `pcfx_disc_read_logical_sector_checked(lba, out2048, reason)`, maps an
  absolute LBA to its 2048 user bytes through the selected data track's start
  and user-sector count and types every refusal. The older
  `pcfx_disc_read_logical_sector(lba, out2048)` is a wrapper over it.
- Every read checks the 12-byte raw sync pattern before serving user bytes.
- The drive's TOC, leadout, READ, SEEK and READ HEADER use the same absolute
  coordinate system as the boundary read.
- Every refusal is a typed, path-free token. No refusal contains a `/`, a host
  path, a digest, a firmware byte or a guest value.
- The parser is bounded, path-contained, open-once and sanitizer-clean.

## What this does not claim

- No ISO-9660 filesystem and no directory traversal.
- No retail media and no audio track playback. A multi-track cue is admitted,
  but only its first data track is mapped; audio tracks are not reported or
  played.
- No firmware admission (that is the core's BIOS path, not this module).
- No EDC/ECC validation in the boundary; the reference validates raw sectors at
  read time (see "EDC rule").
- No concurrent loads. The parser is called once per load on one
  adapter-owned descriptor (see "Limits").

## The one sector boundary

`src/pcfx_disc.c` exposes three calls:

```c
bool pcfx_disc_open_cue(const char *cue_path,
                        struct pcfx_disc_view *view,
                        enum pcfx_disc_refusal *reason);
bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE]);
bool pcfx_disc_read_logical_sector_checked(const struct pcfx_disc_view *view,
                                           uint32_t lba,
                                           uint8_t out[PCFX_DISC_USER_SIZE],
                                           enum pcfx_disc_refusal *reason);
```

The checked read is the contract: it sets `reason` to `ok` on success and to a
typed refusal on failure, and it never touches `out` on failure. The bool read
is a wrapper that passes a null reason.

`src/ovadrive_media.c` wraps the parser for a host adapter: it owns the open
descriptor and refuses any path that is not a `.cue`. The machine borrows the
`struct pcfx_disc_view`; it never opens a file.

The view records the host-owned `fd`, the image size, the image offset (zero
for a cue), the physical `sector_count`, the selected data track's
`index01_file_sector`, its absolute `track_start_lba`, its
`track_user_sectors`, the raw mode and `present`. All zero, with `fd == -1`, is
"no disc".

## Accepted cue subset

The parser admits a retail-shaped mixed-mode cue: one or more `FILE` entries,
tracks numbered `1`..`N` without a gap, and the selected first data track
(`MODE1/2352` or `MODE2/2352`) mapped at its absolute start:

```cue
CATALOG 1234567890123
FILE "audio disc.bin" BINARY
TRACK 01 AUDIO
INDEX 00 00:00:00
INDEX 01 00:02:00
FILE "data disc.bin" BINARY
TRACK 02 MODE1/2352
INDEX 01 00:00:00
```

- `FILE <token> BINARY`. The token may be quoted (`FILE "data disc.bin"
  BINARY`, the standard form) and a quoted token may contain spaces, or it may
  be unquoted. Both forms get the same containment rules. There may be up to
  thirty-two `FILE` entries, and a track belongs to the most recent one.
- `TRACK <nn> AUDIO|MODE1/2352|MODE2/2352`. Tracks are numbered `01`..`NN`
  without a gap. `AUDIO` is an admitted track mode; it is refused only when the
  whole cue has no data track. There may be up to thirty-two tracks.
- `INDEX 00|01|02+ <mm:ss:ff>`. `INDEX 00` and `INDEX 01` participate in the
  mapping; a higher index is accepted and ignored. A duplicate `INDEX 00` or
  `INDEX 01`, an index before a track, an `INDEX 00` after `INDEX 01`, or an
  `INDEX 00` past its `INDEX 01` is refused.
- `PREGAP <mm:ss:ff>` and `POSTGAP <mm:ss:ff>`. A track may carry one of each;
  a track with both `INDEX 00` and `PREGAP` is refused.
- The metadata directives `CATALOG`, `REM`, `TITLE`, `PERFORMER`, `SONGWRITER`,
  `ISRC`, `CDTEXTFILE` and `FLAGS`, matched on the first word by prefix and
  case-insensitively; the rest of the line is ignored. They may appear before
  the first `FILE` or inside a track.
- Blank lines are ignored.
- Every other directive is refused with `disc-unknown-directive`.
- A cue with no data track is refused with `disc-mode-audio`.

### FILE containment

Every `FILE` token is a single path component resolved under the cue's own
directory. The parser refuses, before building any path:

- an absolute prefix (`/`),
- a `..` component,
- a path separator (`/` or `\`),
- a drive colon (`:`),
- a wildcard (`*`, `?`, `[`, `]`),
- an empty token.

After resolution it refuses a symlink and any non-regular file. The selected
data track's file is opened once with `O_NONBLOCK` (and `O_NOFOLLOW` where
available) and confirmed with `fstat` to be a regular file of positive size and
a whole multiple of 2352 bytes. Every other referenced file is stat-only: it
must be a regular, positive, 2352-multiple file with no symlink, and it is
never opened, read or played.

## Refusal tokens

`pcfx_disc_refusal_token` maps each refusal to a stable token. No token contains
a `/`.

| Token | Meaning |
|-------|---------|
| `missing` | The `.cue` itself is absent. |
| `unreadable` | The `.cue` could not be read or fstat'd. |
| `not-regular` | The `.cue` is not a regular file. |
| `disc-oversized` | The `.cue` is larger than 64 KiB, or the image larger than 2^32 sectors. |
| `disc-empty` | The `.cue` is empty, or a referenced file is empty. |
| `disc-malformed` | A missing or doubled `FILE`, a `TRACK` without a `FILE`, a bad MSF, or an invalid track/index/pregap shape. |
| `disc-line` | A cue line is longer than 512 bytes. |
| `disc-token` | A cue token is longer than 256 bytes. |
| `disc-mode` | An unrecognised track mode. |
| `disc-mode-2048` | `MODE1/2048` or `MODE2/2048`. |
| `disc-mode-2336` | `MODE2/2336`. |
| `disc-mode-2324` | `MODE2/2324`. |
| `disc-mode-audio` | The cue has no data track (audio-only). |
| `disc-no-index` | A track with no `INDEX 01`. |
| `disc-form2` | A Mode 2 sector whose raw offset 18 bit 5 is set. |
| `disc-mode-mismatch` | The image's raw mode byte at offset 15 differs from the track mode. |
| `disc-path` | An unsafe `FILE` token (absolute, `..`, separator, wildcard, colon, empty). |
| `disc-symlink` | A resolved file is a symlink. |
| `disc-bin-missing` | A resolved file is absent. |
| `disc-bin-unreadable` | A resolved file could not be opened or read. |
| `disc-bin-not-regular` | A resolved file is not a regular file. |
| `disc-not-2352-multiple` | The image size is not a multiple of 2352. |
| `disc-not-cue` | The adapter was given a path that is not a `.cue`. |
| `disc-unknown-directive` | An unrecognised directive line. |
| `disc-read-below-track` | A read below the data track's absolute start. |
| `disc-read-past-track` | A read at or past the data track's start plus user sectors, or a file sector past the image. |
| `disc-sync-mismatch` | A sector whose 12-byte raw sync pattern is not `00 FF FF FF FF FF FF FF FF FF FF 00`. |
| `disc-null` | A null argument. |

The checked-in `tests/disc-refusal-tokens.txt` lists one token per line in enum
order, and the disc witness compares it to `pcfx_disc_refusal_token` for every
enum value.

## Pregap and user-data offsets

- `track_start_lba` is the selected data track's absolute start LBA and
  `track_user_sectors` its user-sector count.
- A read computes `file_sector = index01_file_sector + (lba - track_start_lba)`
  with checked arithmetic. A read below `track_start_lba`, or at or past
  `track_start_lba + track_user_sectors`, is refused with
  `disc-read-below-track` or `disc-read-past-track` and serves no bytes.
- Track 1 starts at 0 and its pregap sits before LBA 0. A later track's start is
  the previous track's user sectors plus its postgap plus this track's own
  pregap (`INDEX 01 - INDEX 00`, or `PREGAP`, never both).
- A shared `FILE` and a second data track never serve a neighbouring or audio
  sector: the bound is the selected track's user-sector count, not the file
  length, so a data track followed by audio in the same file refuses the next
  audio sector, and a two-data-track cue refuses the second track.
- Every read checks the 12-byte raw sync pattern `00 FF FF FF FF FF FF FF FF
  FF FF 00` at raw offset 0 before serving user bytes, and refuses a mismatch
  with `disc-sync-mismatch`. Admission checks the first two logical sectors the
  same way, so a cue with a bad sync never reaches a read.
- The cue's `INDEX 01` is a **file offset**, not a logical LBA. The parser
  computes `index01_file_sector` from the MSF; the 150 is never added twice.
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
- Arithmetic is checked: the file sector stays inside the image and
  `offset <= image_size - 2352`; the boundary `pread`s exactly 2352 bytes per
  sector from the one open descriptor. The whole image is never loaded.
- The absolute LBA space is 32-bit. A track whose start plus user-sector count
  exceeds `UINT32_MAX` has no representable leadout and is refused as
  `disc-malformed` at admission.

## Authored mixed-mode matrix

**Status:** implemented by Phase 21 plan 21-03.

`tools/make-disc-matrix.c` generates the authored matrix into the gate scratch
directory at gate time; no binary fixture, image, `.bin` or `.cue` is committed.
The generator writes one directory per case, each holding a `.cue` and the raw
2352 images it names, with a valid sync pattern, BCD MSF, mode byte, user data
and EDC. `tests/disc_matrix_witness.c` admits every case and reads it through
the checked boundary read.

The eleven positive shapes each place the 16-byte magic at the selected data
track's `INDEX 01` file sector and the `start=2`/`count=1` header at the next
file sector's user `+32`/`+36`:

- audio-first with an in-file pregap (`INDEX 00`/`INDEX 01`);
- an explicit `PREGAP 00:02:00` with `INDEX 01 00:00:00`;
- `POSTGAP 00:02:00` before the data track;
- a shared `FILE` whose data `INDEX 01` is the audio user-sector count;
- a spaced quoted `FILE` name (`FILE "data disc.bin" BINARY`);
- `CATALOG` before the first `FILE`;
- `INDEX 02` and `INDEX 03` after `INDEX 01`;
- a second non-boot data track in a separate file (the first is selected);
- ten separate `FILE` entries (nine audio tracks, then the data track), past
  the old eight-file cap (`many-files`);
- Mode 1; and
- Mode 2 Form 1 (user data at raw offset 24).

The four negative controls are in-bounds and serve 2048 bytes at a pinned LBA,
failing only the magic/header predicate:

| Control | Pinned LBA | What it proves |
|---------|-----------|----------------|
| one-sector shift | 50 | A read one file sector late does not find the magic. |
| audio length omitted | 50 | Omitting the preceding audio length does not move the magic into place. |
| audio length doubled | 150 | Doubling the preceding audio length does not move the magic into place. |
| magic at file sector 0 | 0 | A magic at the file's first sector is not served at the declared start. |

Each control's pinned LBA is at or above its declared start and below the
declared start plus the selected track's user-sector count, so the read returns
true and serves bytes; a refused or out-of-track read is a witness failure. The
one-sector shift and the two audio-length controls are read at the pinned LBA,
not at `track_start_lba`, because a read at the declared start would map back to
`INDEX 01` and cancel the length change.

The canonical gate builds the generator, runs it into scratch, and runs the
witness in the `O2` build and again under ASan/UBSan
(`sanitized-disc-matrix`).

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

- Up to thirty-two `FILE` entries and thirty-two tracks; a `FILE` can never
  outnumber the tracks that reference it, so a cue with one `FILE` per track is
  admitted. The first data track by number is selected; an audio-only cue is
  refused and later tracks are not reported or played.
- The `.cue` is bounded to 64 KiB, a line to 512 bytes and a token to 256 bytes.
- Every referenced image must be a regular file whose size is a positive
  multiple of 2352.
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
| `0x44` | READ HEADER | 8 bytes: `[0]=mode`, `[4..7]=LBA` (or BCD MSF when `cdb[1] & 2`). An LBA below the track start or at/past the absolute leadout is `0x05`/`0x22`. |
| `0x08` | READ(6) | One sector per unit; `sc==0` means 256. |
| `0x28` | READ(10) | `sc==0` means 0; `sc==0` at the leadout is `0x03`/`0x16`. |
| `0x43` | READ TOC | `4 + 8*(tracks+1)` bytes, capped by `alloc`; `[0..1]=length-2`, `[2]=first`, `[3]=last`; the data track entry is at its absolute start and the leadout entry at the absolute leadout; MSF bit `cdb[1] & 2`. Invalid parameters are `0x05`/`0x22`. |
| `0x0B` | SEEK(6) | GOOD; below the track start or at/past the absolute leadout is `0x05`/`0x25`. |
| `0x2B` | SEEK(10) | GOOD; same refusal. |
| `0x1B` | START/STOP UNIT | GOOD (a no-op). |
| `0x1E` | PREVENT/ALLOW | `0x05`/`0x27`. |
| `0x1A` | MODE SENSE(6) | Header, block descriptor and pages `0x00`, `0x3F`, `0x28`, `0x29`, `0x2A`, `0x2B`, `0x0E`. An unsupported page or PC is `0x05`/`0x22`. |

Any other opcode is `0x05`/`0x20`. The CDB length is the reference's
`RequiredCDBLen` group length, so the drive collects exactly the bytes it will
dispatch; a short block never dispatches.

READ counts are capped by the absolute leadout
(`track_start_lba + track_user_sectors`), and a read below the track start or
past the leadout reports `0x05`/`0x25` and serves no bytes, including a
zero-count READ(10). A zero-count READ(10) exactly at the leadout is the
reference's `0x03`/`0x16` medium error. READ TOC, SEEK and READ HEADER use the
same absolute coordinate system, so a cue with a two-second pregap or a nonzero
start is not mistaken for its physical file length. The FIFO is one 2048-byte
sector and is never allocated per command.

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
`sector_count = image_size / 2352`, `mode = 1`, `index01_file_sector = 0`,
`track_start_lba = 0` and `track_user_sectors = sector_count`.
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
