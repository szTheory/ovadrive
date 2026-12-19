# PC-FX Reset Witness

`tools/check.sh` runs a source-only V810 reset witness. It builds an original
1 MiB ROM image in test-owned memory, resets the internal machine at
`0xfffffff0`, fetches through the PC-FX ROM window, executes the
[implemented instructions](#instructions), and observes a RAM marker through the checked machine
interface.

## Instructions

Instruction halfwords and RAM words are assembled explicitly in little-endian
order. The machine implements:

- Loads and stores: `LD.B`, `LD.H`, `LD.W`, `ST.B`, `ST.H`, `ST.W`. Byte and
  halfword loads sign-extend.
- Ports: `IN.B`, `IN.H`, `IN.W`, `OUT.B`, `OUT.H`, `OUT.W`. Byte and halfword
  reads zero-extend. A word access is two halfword accesses, port `p` (low
  half) then `p|2`.
- Moves and arithmetic: `MOV`, `MOVEA`, `MOVHI`, `ADD`, `ADDI`, `SUB`, `CMP`,
  `MUL`, `MULU`, `DIV`, `DIVU`, including the five-bit immediate forms of
  `MOV`, `ADD` and `CMP`.
- Logical and shift: `OR`, `AND`, `XOR`, `NOT`, `ORI`, `ANDI`, `XORI`, and
  `SHL`, `SHR`, `SAR` by register or immediate.
- Flow and conditions: all 16 branch conditions, `SETF`, `JMP`, `JR`, `JAL`,
  `RETI`, `HALT`.
- System registers: `LDSR` and `STSR`. Read-only and reserved registers ignore
  writes and reserved numbers read zero. No instruction cache is modeled: the
  cache control enable bit is stored and a clear command does nothing.

Loads, stores and ports take a signed 16-bit displacement and clear the low
address bit for halfwords or the low two bits for words. r0 reads as zero and
ignores writes, while flags and accesses still happen. `JR` and `JAL` use the
current PC plus a signed, even 26-bit displacement. Branches take a signed
nine-bit byte offset with bit 0 ignored. `JMP` clears bit 0 of its target.

`DIV` or `DIVU` by zero raises the V810 exception (code `0xFF80`) with the
divide as the restore address and registers and flags unchanged. With `PSW` NP
and EP clear it saves `EIPC` and `EIPSW` and enters `0xFFFFFF80`; with EP set it
is duplexed through `FEPC` and `FEPSW` to `0xFFFFFFD0`. With NP set, as after
reset, the guest stops with `zero-divide`; a real V810 writes three words from
address 0 before halting, which Ovadrive does not. The divide is charged its
usual clocks and entry adds none; neither timing is established on hardware.

The gate also runs 60 instruction cases borrowed from
[sp00nznet/vbrecomp](https://github.com/sp00nznet/vbrecomp) under the MIT
licence, with the notice and changes in `tests/vbrecomp_cases.h`. They come from
a Virtual Boy project and are not hardware evidence.

Not implemented, and stopped as unsupported:

- `TRAP` is not implemented. The only deliveries are the zero-divide exception
  above and the maskable [interrupts](#timer-and-interrupts).
- `EI` and `DI` encodings are Virtual Boy additions and are not valid here.
- Bit-string, floating-point and `CAXI` instructions are outside this scope.
- Reserved opcodes.
- Cache dump and restore commands, which depend on cache contents. The `LDSR`
  changes nothing.

A guest stop records the first cause and changes no PC, register, flag or RAM:
`unaligned-fetch`, `unmapped-fetch`, `unsupported-opcode`, `unmapped-load`,
`unmapped-store` (including any write to ROM; the ignored window listed under
[reference-behavior regions and ports](#reference-behavior-regions-and-ports)
takes data stores), `unmapped-io` (a port with no
callback and no built-in row, or a callback that refuses) and `zero-divide`. Causes raised after the instruction
was fetched also record its opcode number. An access refused at the built-in
KING data port also records the selected KING register number, and no other
guest value. A `HALT` that nothing modeled can end stops with `halt-no-wake`
at the `HALT` address. One effect can remain: if a device
refuses the second half of `OUT.W`, the first halfword write stays in the
device.

This behavior was checked against a pinned emulator, not against hardware.

## Reference-behavior regions and ports

Each row follows one pinned emulator, not hardware. Anything not listed still
stops the guest. The port rows apply only while no port callback context is
attached; with one attached, the callbacks alone decide.

| Region or port | Access | Modeled behavior |
| --- | --- | --- |
| `0x00200000` to `0x00ffffff` | data loads and stores, all widths | loads read all one bits; stores ignored |
| `0xf8000000` to `0xffefffff` | data stores, all widths | ignored |
| port `0x007FFFF0` | word reads | 0: nothing answers there in the pinned emulator; the stock boot reads it; writes and every other unmapped port stop |
| memory `0x807FFFC0` | halfword loads | 0: in the pinned emulator this mirrors a port no device answers; the stock boot reads it; other widths, neighbours and stores stop |
| port `0x700` | writes | external bus reset latch, discarded; reads stop |
| `0xe0000000` to `0xe7ffffff` | data loads and stores, all widths | internal backup memory, 32 KiB of bytes at even addresses, repeating every `0x10000`; odd bytes read all ones and ignore stores |
| `0xe8000000` to `0xe9ffffff` | data loads and stores, all widths | external backup memory, a second 32 KiB with the same repeat; an odd byte address reaches the byte below it |
| `0xea000000` to `0xefffffff` | data loads, all widths | read all one bits; stores stop |
| port `0xC80` | writes | backup memory write enables: bit 0 internal, bit 1 external; 0 at reset; reads of the port stop |
| ports `0x00`, `0x80`, `0x40`, `0x42`, `0xC0`, `0xC2` | halfword reads | [pad scan](#pad-scan) status and data of an idle console; byte reads and data writes stop |
| ports `0x00`, `0x80` | writes | [pad scan](#pad-scan) control, low 3 bits kept, 0 at reset |
| even ports `0x100` to `0x13E` | writes | sound registers, discarded, since they change only what is heard; reads stop |
| even ports `0x200` to `0x216` | writes | RAINBOW decoder settings, discarded; reads stop |
| port `0x300` | writes, halfword reads | write: the selected encoder register, low 5 bits kept, 0 at reset; read: video encoder status from the [machine clock](#machine-clock-and-video-status), with the selected encoder register in bits 0 to 4; byte reads stop |
| port `0x304` | writes | video encoder data for the selected register: `0x00` keeps the full 16-bit picture mode; `0x01` keeps a 9-bit palette write offset; `0x02` keeps one 16-bit Y8U4V4 palette entry at the masked offset and advances the offset modulo 512; `0x04` to `0x06` keep a full 16-bit palette offset and `0x07` keeps eight bits; `0x08` and `0x09` keep 11 and 15 bits (`0x0777` and `0x7777`); `0x0a` through `0x15` are accepted and discarded; `0x03` and every other register and all reads stop |
| ports `0x400`, `0x500` | writes, byte and halfword reads | write: register select of the two video display controllers, low 5 bits kept, 0 at reset; read: the [vertical blank](#vertical-blank-interrupt) status in bit 5 and the [transfer](#video-memory-and-transfers) status in bits 3 and 4, all cleared by the read; bit 6 shows a held video memory write; the other bits are 0, since their enables stop |
| ports `0x404`, `0x504` | writes | video display controller data: `0x00` and `0x02` write [video memory](#video-memory-and-transfers); `0x05` is kept with the collision, overflow and raster enables clear; `0x0C` and `0x0D` time the [vertical blank](#vertical-blank-interrupt); `0x0F` to `0x13` drive the [transfers](#video-memory-and-transfers); `0x06` to `0x0B` and `0x0E` are accepted and discarded; a byte write sets the whole register to the byte; every other register and all reads stop |
| port `0x600` | writes, halfword reads | write: KING register select, low 7 bits kept, 0 at reset; read: the selected number, plus bit 11 for a pending [raster interrupt](#raster-line-interrupt), which the read clears, and bit 10 for a pending [ADPCM interrupt](#adpcm-playback), which it does not; every other source needs an enable, DMA transfer or disc that stops; taken from pinned emulator behavior; byte reads stop |
| ports `0x604`, `0x606` | writes | KING data, low and high half: accepted for registers that only keep a value (`0x09`, `0x0A`, `0x0C`, `0x0D`, `0x0F`, `0x10`, `0x12` to `0x16`, `0x20` to `0x25`, `0x28` to `0x3D`, `0x41` to `0x43`, `0x61`); of these the BG0 subset `0x12` to `0x16`, `0x20` to `0x23`, `0x2c` and `0x30`/`0x31` is retained, with `0x12`, `0x13` and `0x14` low-half-only, `0x14` write-only and auto-incrementing through a four-bit address, the four base registers keeping eight bits and ignoring the high half, `0x16` four bits, `0x2c` sixteen bits and `0x30`/`0x31` eleven bits each; `0x00` to `0x03` drive the [empty CD drive](#empty-cd-drive), for `0x08` when bits 0 and 1 of the written half are clear, and for `0x0B` when the low half enables and starts nothing, `0x50` to `0x52`, `0x58` to `0x5A` and `0x5C` to `0x5E` drive [ADPCM playback](#adpcm-playback), `0x40` and `0x44` drive the [raster interrupt](#raster-line-interrupt); every other register stops |
| ports `0x604`, `0x606` | reads | KING sub-channel data, register `0x08`: 0, since no medium delivers any and enabling its capture stops; taken from pinned emulator behavior; the drive and kept registers are below; every other register and all other reads stop |
| ports `0x604`, `0x606` | halfword reads and writes | KING memory data, register `0x0E`: one halfword at the kept read address (`0x0C`) or write address (`0x0D`), which then moves by its signed 10-bit step (bits 18 to 27) inside its low 17 bits; bit 31 picks one of two pages of 262144 halfwords, zeroed at reset (the pinned emulator preloads a fill value); emulator behavior; byte reads stop |
| ports `0x604`, `0x606` | halfword reads | nothing to report: the [sound status](#adpcm-playback) for register `0x53`, and 0 for numbers with no readable register (any but `0x00` to `0x10`, `0x15` and `0x53`); emulator behavior; byte reads stop |
| ports `0x604`, `0x606` | halfword reads | what was written to the selected register, 0 at reset, for `0x09` (DMA address, 18 bits), `0x0A` (DMA size, 18 bits, even), `0x0C` and `0x0D` (KRAM addresses), `0x0F` (page setting, low half at either port), `0x10` (background mode, 16 bits) and `0x15` (1 bit, either port); `0x0B` reads 0, no transfer interrupt, since starting a transfer stops; apart from `0x00` to `0x08` and the reads with nothing to report, every other register and byte reads stop; no transfer is modeled; a port write carries only its access width. The retained BG0 registers `0x12` to `0x16`, `0x20` to `0x23`, `0x2c` and `0x30`/`0x31` are kept but not guest-readable, because the existing rule still returns 0 for numbers above `0x10` other than `0x15` |
| port `0x602`; ports `0x604`, `0x606` | reads | [empty CD drive](#empty-cd-drive): the lines at `0x602`, and registers `0x00` to `0x07` at the data ports |
| ports `0xE00`, `0xE40`, `0xE80`, `0xEC0` | halfword reads and writes | [interrupt controller](#timer-and-interrupts): pending (read only), mask and two priorities; byte accesses stop |
| ports `0xF00`, `0xF80`, `0xFC0` | halfword reads and writes | [timer](#timer-and-interrupts): control, period and counter (read only); byte accesses stop |

In both backup memories a halfword load returns one byte with a zero upper byte,
a halfword store keeps the low byte, and a word is two halfwords. A store to a
disabled memory succeeds and changes nothing; loads are never gated. The pinned
emulator's setting that disables backup memory is not modeled.

Backup memory starts blank in Ovadrive: every cold reset fills both with zeros
and nothing is persisted. The pinned emulator preloads a structure there, which
is not copied, so the boot path may differ from it. This choice is reversible.

## Empty CD drive

The built-in drive has its tray closed and no disc. This follows the pinned
emulator, whose libretro build is not known to boot without a disc, so the path
has no reference run. After a cold reset the bus is free, every line and
register is 0 and no sense is pending.

The console writes through KING registers: `0x00` the data lines, `0x01` SEL
(`0x04`), ACK (`0x10`) and RST (`0x80`), `0x02` the mode and `0x03` the
expected phase (3 bits). ATN stops the guest. While RST is held,
writes to `0x00`, `0x02` and `0x03` are ignored; its rising edge frees the bus
and clears the data lines, mode and expected phase. High halves are ignored.
Writes to `0x04` to `0x06` are not part of the drive model.

| Read | Value |
| --- | --- |
| `0x00` | the data lines |
| `0x01` | control bits `0x97` as written, or `0x80` alone while RST is set |
| `0x02`, `0x03` | the mode and expected phase |
| `0x04`, port `0x602` | the lines: SEL `0x02`, I/O `0x04`, C/D `0x08`, MSG `0x10`, REQ `0x20`, BSY `0x40`, RST `0x80` |
| `0x05`, low half | ACK `0x01`, `0x08` when I/O, C/D and MSG match the expected phase, the interrupt `0x10` and a ready byte `0x40`; 0 while RST is set |
| `0x05`, high half | the received byte; see transfer mode |
| `0x06` | the last received byte, 0 before one |
| `0x07` | `0xFF`; the read acknowledges the interrupt |

SEL while the bus is free starts the command phase. Every command that needs a
disc (`0x00`, `0x08`, `0x0B`, `0x1B`, `0x25`, `0x28`, `0x2B`, `0x34`, `0x42`
to `0x45`, `0x47` to `0x49`, `0x4B`, `0xA5`, `0xA8`, `0xA9`, `0xD2` and `0xD8`
to `0xDE`) returns check condition (`0x02`) with sense not ready, no disc (key
`0x2`, code `0x0B`). Request sense (`0x03`) returns 18 bytes and clears the
sense. Prevent or allow removal (`0x1E`) returns check condition with sense
illegal request (key `0x5`, code `0x27`), as the pinned emulator does. Every
other command stops the guest at the write that completes it.
Status and message are each acknowledged before the bus is free.

### Transfer mode

Mode bit 1 turns it on. A request for a byte outside the expected phase then
raises the drive's interrupt: the KING interrupt source, and bit 14 of the
status at port `0x600`. A write of register `0x07` starts a receive. In the
data-in phase each requested byte becomes ready, and reading it at the high
half of register `0x05` takes it and moves the drive on. Clearing mode bit 1
ends the receive, drops the interrupt and releases ACK; a drive reset does the
same. Reading that half with no byte ready during a receive stops the guest, as
do sending and transfers to KING memory.

Two choices differ from the pinned emulator. The drive changes phase on the
console write that causes it, including raising REQ for the first byte of a
reply, where the emulator does so a little later. A drive reset also drops a
partly received command, so a command buffer cannot overflow. In transfer mode
a byte is ready as soon as it is requested, where the emulator takes 10 clocks.

## Machine clock and video status

Each machine instance counts guest time in ticks of the console master clock,
nominally 21.47727 MHz. Cold reset sets it to 0. An instruction that executes
adds time, and a halted step moves the clock to the timer expiry or vertical
blank that wakes the CPU; a guest stop and an interrupt entry add none. Host time never enters it. An
access observes the clock as it was before its own instruction is charged.

The costs come from Table 5-11 of NEC's V810 Family user's manual,
U10082EJ1V0UM00.

| Instructions | Ticks | Source |
| --- | --- | --- |
| `MOV`, `ADD`, `SUB`, `CMP`, logic, shifts, `SETF`, five-bit immediate forms, `MOVEA`, `ADDI`, `MOVHI`, `ORI`, `ANDI`, `XORI` | 1 | NEC U10082EJ1V0UM00 Table 5-11 |
| `MUL`, `MULU` | 13 | NEC Table 5-11 |
| `DIV` | 38 | NEC Table 5-11 |
| `DIVU` | 36 | NEC Table 5-11 |
| `JMP`, `JR`, `JAL`, taken branch | 3 | NEC Table 5-11 |
| Branch not taken, including the never condition | 1 | NEC Table 5-11 |
| `RETI` | 10 | NEC Table 5-11 |
| `LD.B`, `LD.H` | 3 | NEC Table 5-11, a load executed alone |
| `LD.W` below `0x01000000` (32-bit bus) | 3 | NEC Table 5-11; bus width from the pinned emulator |
| `LD.W` elsewhere (16-bit bus) | 5 | NEC Table 5-11; bus width from the pinned emulator |
| `ST.B`, `ST.H`, `ST.W` | 1 | NEC Table 5-11, a single store |
| `IN.B`, `IN.H` | 3 | NEC Table 5-11 |
| `IN.W` | 5 | NEC Table 5-11 |
| `OUT.B`, `OUT.H`, `OUT.W` | 1 | NEC Table 5-11, a single output |
| `LDSR`, `STSR` | 1 | the pinned emulator; the table gives no figure, so this is the least certain row |
| `HALT` | 1 | Ovadrive's choice; no figure was found in the table |

The NEC counts are minimums with a cache hit, no hazard and no wait, so the
clock is an approximate lower bound. Instruction fetch, wait states, pipeline
and cache effects and the counts that depend on the preceding instruction are
not modeled.

The video encoder status follows one pinned emulator, not hardware:

| Item | Behavior |
| --- | --- |
| Line | 1365 ticks; a frame is 263 lines, or 262 when video mode bit 0 is set |
| Line start | the point where the line number increments, inside horizontal blanking |
| Active span | ticks 293 to 1316 of a line, on lines 22 to 261 |
| Bits 0 to 4 | selected encoder register, as last written to port `0x300` |
| Bits 5 to 13 | line number |
| Bit 14 | 1 on the odd field of interlaced output, else 0 |
| Bit 15 | 1 in the active span |

The picture mode is 0 at reset and is written through port `0x304` with encoder
register `0x00`. The machine keeps the whole 16-bit word. Bit 0 selects 262
lines, bit 1 interlace and bit 3 the 3:1 dot clock; bits 6 and 7 select the
video display controller combine; bits 8 and 9 enable its background and
sprites; bits 10 to 13 enable KING backgrounds 0 to 3 and bit 14 enables
RAINBOW. Bits 4, 5 and 15 are kept and not consulted by the pinned emulator;
its color depth is in the video display controller control register. The
machine keeps the current line, the tick at which it began and the field, and
steps them forward line by line under the old mode before a mode write takes
effect, so a write never moves the line or tick. The frame length applies at
each line step; a write that shortens the frame while line 262 is current is
followed by line 1. Interlace is sampled when the line wraps to 0, and the
field changes only between two interlaced frames, so the first interlaced
frame is even. Ovadrive puts clock 0 at the start of line 0 of an even field.
The emulator's start offset is not copied, and the hardware phase at reset is
unknown.

The video display controller can stay busy for a few dot clocks after a VRAM
data write. Ovadrive completes that write at once unless a
[transfer](#video-memory-and-transfers) is running.

## Palette and backdrop

The machine keeps the 512-entry Y8U4V4 palette and the four palette offset
registers (encoder registers `0x04` to `0x07`) exactly as the guest writes them.
Encoder register `0x01` holds the write offset and register `0x02` writes one
entry and then advances that offset, wrapping at 512. The offset registers are
kept for the layer renderer; they do not change the backdrop.

Every uncovered pixel is converted palette entry 0 when
`picture_mode & 0x7F00` is non-zero, and `0x00000000` when no layer bit is set.
Until a layer is rendered, entry 0 is therefore the whole frame.

An entry holds Y in the high byte, U in the high nibble and V in the low nibble,
with the two nibbles expanded to eight bits and both taken relative to 128. Each
channel is Y plus a chroma term computed from two integer coefficients in units
of 1/65536, truncated toward zero and clamped to 0 to 255; the result is
`0x00RRGGBB`. The conversion is reference-derived, not hardware-verified. It
reproduces the pinned beetle-pcfx palette conversion (`mednafen/pcfx/king.cpp`,
`FXVCE_Write16` and the `YUV888_TO_PF` path) as integer arithmetic, and no
hardware measurement confirms it.

### Background layer 0

This section is reference-derived, not hardware-verified. KING BG0 is composed
over the entry-0 backdrop only when the VCE picture-mode bit `0x0400`, KING
`0x15` bit 0 and a KING `0x12` BG0 priority nibble of 1 to 7 all hold, and the
VCE `0x09` BG0 nibble is not `0xF`. The conventional case additionally requires
mode 2 with BAT bit 3, BGSize nibbles 3 to 10 with the main and sub sizes equal,
no affine master enable, matching endless sub-bases and a microprogram with the
canonical CG and BAT fetch order.

A BAT entry supplies the palette bank in bits 12 to 15 and a 12-bit tile number.
A tile is 8x8 KING pixels, sixteen halfwords at two per row, and its row is
`YOffset & 7`. Palette index 0 is transparent. The renderer doubles the
register-0x05 offset, the `palette_offsets[1] << 1` computation in
`src/pcfx_video.c`, before adding the bank and pixel, so the composed palette
index is `(2 * (offset from register 0x05) + bank * 16 + pixel) & 0x1ff`. The
video frame witness already pins an offset of 1 to composed palette entry 3.
The 256x240 reference window is drawn at 2x into the 512x480 seam, and only the
main page is read. An
unconventional mode, size, base relationship or microprogram declines to the
backdrop. The host-only `bg0_masked` ablation suppresses the layer without
changing machine state.

A second fast-path branch covers mode 5 (16M direct colour) with BAT bit 3
clear. It is selected only when the same gates hold: the VCE picture-mode bit
`0x0400`, KING `0x15` bit 0, a KING `0x12` BG0 priority nibble of 1 to 7, the
VCE `0x09` BG0 nibble not `0xF`, BGSize nibbles 3 to 10 with the main and sub
sizes equal, no affine master enable, matching endless sub-bases, and a
conventional microprogram with eight CG fetches and no BAT fetch. This is the
branch the qualified stock BG0 state selects.

Mode 5 decodes a linear CG bitmap and looks nothing up in a BAT or the palette.
The window holds 2 raised to the width nibble by 2 raised to the height nibble
source pixels at one halfword address each. Each pair of two adjacent pixels
shares one U and V halfword as a YUV 4:2:2 pair: the pair's high byte is the
even pixel's Y and its low byte the odd pixel's, and the next halfword holds U
in the high byte and V in the low. Y 0 is transparent; every other pixel is converted as full-range
YUV888 through the same fixed-point integer arithmetic as the palette
converter. The 256x240 reference window is drawn at 2x into the 512x480 seam,
and only the main page is read. A mode-5 state with BAT bit 3 set, any other
mode, or any gate failure declines to the backdrop. The host-only `bg0_masked`
ablation suppresses either branch without changing machine state.

## Timer and interrupts

The timer and the interrupt controller are not described by NEC's V810 books.
Both follow one pinned emulator; this is emulator behavior, not hardware
evidence. They exist only in the built-in ports, so a guest behind port
callbacks, such as the diagnostic guest, never raises an interrupt.

| Register | Port | Behavior |
| --- | --- | --- |
| Control | `0xF00` | bit 0 interrupt enable, bit 1 run, bit 2 interrupt request; 0 at reset. Writing bit 2 clear acknowledges, writing it set raises the request |
| Period | `0xF80` | 16 bits, 0 counts as 65536; a write applies at the next reload or restart |
| Counter | `0xFC0` | read only; master ticks left, divided by 15 and rounded up, low 16 bits |
| Pending | `0xE00` | read only; bit `0x40` is the timer's request, bit `0x04` the KING raster line, bit `0x10` a finished pad scan and bits `0x08` and `0x02` the vertical blank of the first and second video controller, masked or not |
| Mask | `0xE40` | 7 bits, 1 masks; reads `0xFFFF` after reset until written. The bits are those of Pending |
| Priorities | `0xE80`, `0xEC0` | 12 and 9 bits, 0 at reset; a write is kept only while the mask holds `0x7F`, otherwise accepted and ignored |

The timer ticks once every 15 master clock ticks. A change of the run bit from
0 to 1 loads a full period. While it runs, each expiry reloads the current
period and, with interrupt enable set, sets the request. With run clear the
count is frozen.

Delivery and `HALT` follow NEC U10082EJ1V0UM00. A source's level is 8 plus a
3-bit priority: bits 6 to 8 of the `0xEC0` value for the timer, bits 0 to 2 of
it for the pads, and bits 9 to 11
and 3 to 5 of the `0xE80` value for the first and second video controller, with
bits 6 to 8 of it for the KING. The
highest level of the pending, unmasked sources is taken. It is refused while PSW
`NP`, `EP` or `ID` is set, or when the level is below PSW `I3` to `I0`. On entry `EIPC` takes
the next PC and `EIPSW` the PSW, the low half of `ECR` takes `0xFE00` plus the
level times 16 (the upper half is kept), `EP` and `ID` are set, `AE` is cleared,
`I` becomes the level plus 1, at most 15, and the PC moves to `0xFFFFFE00` plus
the level times 16. Flags do not change.

`HALT` waits for an accepted interrupt, and `EIPC` then holds the address after
it. If no pending source would be accepted and neither the timer, a running pad
scan nor an enabled vertical blank can raise one that would, the next step stops the guest with
`halt-no-wake` instead of waiting. A pending
[transfer](#video-memory-and-transfers) that will interrupt also counts.

Three simplifications:

- Interrupts are accepted only between instructions. A `DIV` or other long
  instruction is not aborted.
- Entry costs 0 ticks, as in the emulator. It is its own instruction attempt.
- The timer is evaluated at the start of each step, so an expiry takes effect at
  the next instruction boundary.

The other sources are those below: the video controllers' vertical blank and
transfers, the pad scan and the KING raster line. No further source exists, and every enable for one still stops the
guest.

### Vertical blank interrupt

Each video display controller can raise one interrupt at the start of its
vertical blank. This follows the pinned emulator's behavior; it is not hardware
evidence. Control register `0x05` bit 3 enables it. When the blank begins with
the enable set, status bit 5 is set and the controller's line to the interrupt
controller stays up until the status at port `0x400` or `0x500` is read.

The blank's line comes from two registers, 0 at reset. Register `0x0C` holds a
sync width in bits 0 to 4 and a display start in bits 8 to 15; register `0x0D`
holds the display height in bits 0 to 8. The blank begins on raster line width
plus start plus height plus 4. If that is past the last line but width plus
start plus 2 is not, it begins at line 0; otherwise the window never opens and
there is no interrupt.

Approximations: the event is at the start of the line, not at a dot inside it;
the registers are used as they stand when the line begins, not latched at sync;
and a display window short enough to open twice in one frame raises once. No
pixel or sprite is drawn.

### Video memory and transfers

Each video display controller has 65536 halfwords of video memory, zeroed at
reset. This follows the pinned emulator's behavior; it is not hardware
evidence. Register `0x00` is the write address. A write of register `0x02`
stores the halfword there and then adds 1, 32, 64 or 128, chosen by bits 11 to
12 of the control register, with 16-bit wrap. No guest read of video memory is
modeled.

Writing register `0x13` keeps a source address and requests a sprite table
transfer. It starts at the next vertical blank line, copies up to 256 halfwords
from the source into the controller's own table, never past `0xFFFF`, and lasts
1024 video clocks. A video clock is 4 master clock ticks, or 3 when picture mode
bit 3 is set as the transfer starts (an Ovadrive choice). Bit 4 of the transfer
control register `0x0F` repeats the transfer every frame. When it ends with bit
0 of `0x0F` set, status bit 3 is set and the controller's interrupt line stays
up until the status is read.

| Item | Behavior |
| --- | --- |
| Copy registers | `0x10` source, `0x11` destination, `0x12` length. A length write requests a copy of length plus 1 halfwords |
| Copy | 4 video clocks a halfword, one at a time and in order; the video clock is taken as the copy starts. The three registers advance, the length ending at `0xFFFF`. Bits 2 and 3 of `0x0F` count the source and destination down. A length write during a copy restarts its timing with the new length |
| Copy end | status bit 4 and the interrupt line, when bit 1 of `0x0F` is set |
| Copy gate | closed at reset; a requested copy starts only while it is open. A sprite table transfer's end opens it. At each frame's first display line, the line after sync width plus display start plus 2, it opens if control bits 6 and 7 are both clear and otherwise closes, ending both running transfers with no status |
| Both at once | a copy does not move while a sprite table transfer runs |
| Busy | a data write while either transfer runs is held, its address taken and advanced at once, and stored when the transfers end; status bit 6 is set only while a write is held, and a read does not clear it. A second data write meanwhile ends the running transfers at once, with their status, stores the held write and then the new one; no time is charged |

A halted guest that waits for a transfer is moved to each vertical blank,
display line and transfer end that can matter in turn, and stays halted until
one raises an accepted interrupt. If none can, it stops with `halt-no-wake`.

Approximations: the pinned emulator also delays some data writes for a few dot
clocks during horizontal blanking, which is not modeled; and every event here is
placed at the start of its line.

### Raster line interrupt

This follows the pinned emulator's behavior; it is not hardware evidence. KING
register `0x40` bit 1 enables the interrupt and register `0x44` holds its line
in bits 0 to 8; both are 0 at reset. When the raster reaches that line with the
enable set, the request is pending until the status at port `0x600` is read,
which shows it in bit 11, or register `0x40` is written. A line past the frame
never comes.

Bit 0 of register `0x40` enables the RAINBOW transfer. In the pinned emulator
the transfer only feeds the picture, so the bit is accepted and nothing is
decoded or timed. Registers `0x41` to `0x43` (address, start line, block count)
are discarded until picture output reads them.

### ADPCM playback

This follows the pinned emulator's behavior; it is not hardware evidence. Two
channels walk KING memory addresses on the machine clock. Samples are not read
and no sound is produced, so the sound-box decoder registers stay discarded.

Register `0x50` holds the channel enables in bits 0 and 1 and the rate in bits 2
and 3. A sample period is 1, 2, 4 or 8 ticks of half a video line, and four
samples use one halfword. Turning a channel on moves its play address to 256
times its start register (`0x58`, `0x5C`). Each halfword moves the address on by
one inside its half of KING memory. One past the end register (`0x59`, `0x5D`)
sets the end flag and either loops (mode bit 0 in `0x51`, `0x52`) or turns the
channel off. Reaching 64 times the midpoint register (`0x5A`, `0x5E`) sets the
midpoint flag. Register `0x53` returns end and midpoint in bits 0 and 1 for the
first channel and 2 and 3 for the second, and clears them. Mode bits 1 and 2
let the end and midpoint raise the KING interrupt, which the same read
acknowledges. Everything is 0 at reset; the pinned emulator's tick phase and its
extra first sample are not reproduced.

### Pad scan

The pad ports model an idle console, with no controller attached and no button
pressed, following the pinned emulator's behavior. Writing port `0x00` or
`0x80` with bit 0 set where it was clear starts a scan of that port. After 1536
master ticks the scan latches: bit 0 of the control clears, the status read at
the same port shows `0x8`, and the pad interrupt line goes up. The latched data
at `0x40` and `0x42` (or `0xC0` and `0xC2`) is zero. Reading the low half
clears that port's latch; the line stays up while either port is latched.

## Witness scope

The machine backs two bus windows with memory: 2 MiB RAM at `0x00000000`
through `0x001fffff`, and a borrowed, immutable 1 MiB ROM span at `0xfff00000`
through `0xffffffff`. Further regions are listed under
[reference-behavior regions and ports](#reference-behavior-regions-and-ports).
ROM admission requires a non-null pointer and exactly 1 MiB; rejected admission
leaves an active instance intact. Reset clears RAM, both backup memories and
the built-in port latches, sets
the PC to `0xfffffff0`, initializes all general registers to zero, and keeps
r0 hardwired to zero. System registers take their documented reset values and
no port callback is attached.

Fetches must be even, and an extended instruction must fit entirely within a
single mapped window before its second halfword is read.

`tests/v810_witness.c` checks each instruction group from literal halfwords,
with expected results and flags stated in the test, and steps every possible
first halfword under the sanitizers.

The test fixture is authored project code, not copied or downloaded media. Its
literal reset halfwords encode `JR -0xf0` (`0xabff`, `0xff10`). The target
instructions form `0x1233ffff` in r1, form `0x00008007` in r2, then store the
word at `0x00008000`; the bus aligns the effective address `0x00008001` down
to that word boundary. The independent test oracle is the literal
`0x1233ffff`, not a value returned by the instruction builder. The marker is
checked only after a successful step.

An instruction attempt is one call to `pcfx_machine_step`, including a call
whose fetch, decode, or data access faults. Attempts are host-budget units and
are not machine clock ticks or elapsed time. The positive witness reaches its marker
on attempt 6 with a 16-attempt ceiling. The harness reports `success`,
`wrong-result`, `budget-exhausted`, `guest-stop`, or `rejected-admission`.
Fault results retain the PC before the failed attempt, cause, and relevant
guest address when representable. For a fetch whose extended width would run
past the address-space end, the report uses the instruction's start address.
Budget exhaustion reports the next guest PC; a fault on the last allowed
attempt remains a guest stop.

The gate runs after the public index and history checks. It requires a C11
compiler available as `cc`, and Clang available as `clang`, for static analysis
and ASan/UBSan. It compiles with `-Wall -Wextra -Wpedantic -Werror`, analyzes
both C translation units, then runs the same controls with address and undefined
behavior sanitizers with recovery disabled. Run it from the checkout root:

```sh
tools/check.sh
```

The existing Actions workflow continues to use this as its only gate. Its
`ubuntu-latest` runner image provides the system C compiler and Clang used by
the script; no package installation is required. See the [GitHub-hosted runner
image inventory](https://github.com/actions/runner-images) for the current
Ubuntu toolchain list.

## Firmware admission and bounded runner

Build the POSIX maintainer runner from the checkout root. The runner uses
the same portable C machine as the authored witnesses and libretro. See
`docs/stock-observer.md` for the derived-only first-frame observer built on the
same admission and bound rules.

```sh
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c \
    tools/firmware-runner.c -o /path/to/local/firmware-runner
```

After separately authorizing the exact lawful local input, qualify it with
`firmware-runner --qualify "$firmware_path"`. This opens a regular file,
validates the 1 MiB size and SHA-256, and exits before guest reset. The
expected digest is
`4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417`.
[Mednafen PC-FX firmware documentation](https://mednafen.github.io/documentation/pcfx.html#Section_firmware_bios)

`--count-writes`, placed before `--run` or `--run-prefix`, ends the record with
`discarded-writes=N`: how many writes the machine accepted and kept nothing
from, with no addresses or values. Counted are RAINBOW and sound ports, the bus
reset port, a priority write while a source is unmasked, video controller
registers `0x06` to `0x0B` and `0x0E`, encoder registers `0x0a` to `0x15`,
accepted KING registers with no storage such as `0x24` (the BG1 BAT base), and
stores above RAM or into the ignored window. Encoder registers `0x00` to `0x02`
and `0x04` to `0x09` keep a value and are not counted; the KING BG0 subset
`0x12` to `0x16`, `0x20` to `0x23`, `0x2c` and `0x30`/`0x31` is retained and is
not counted. The discarded encoder range is now 0x0a through 0x15; register
0x0a is the first discarded encoder example. A word
port write counts twice. Kept and refused writes, writes
to attached port callbacks, and behaviour a modeled device is meant to have
(disabled backup writes, ignored high halves, the unkept RAINBOW enable bit) are
not counted.

For an authorized guest run, use
`firmware-runner --run "$firmware_path" ATTEMPTS MILLISECONDS NEXT_PC RAM_ADDRESS EXPECTED_WORD`.
Each run revalidates the exact buffer passed to the machine, clears guest
state at cold reset, and starts without device callbacks. Numbers accept
decimal or `0x` hexadecimal. Supply 1 to 200,000,000 instruction attempts
and 1 to 120,000 milliseconds. Use an even next PC and a word-aligned RAM
address. After each successful step, the runner checks the new PC. At its
first match, it compares the requested RAM word, including an expected zero.

For a reference-derived reset prefix, use
`firmware-runner --run-prefix "$firmware_path" ATTEMPTS MILLISECONDS EXPECTED_WORD NEXT_PC...`.
Supply two to eight expected ROM PCs, in order, and at most eight
instruction attempts. The runner compares each successful step with
the corresponding PC and stops at the first mismatch. After the last
PC matches, it compares the RAM word at address zero. Arriving at the
handler before completing the declared sequence does not report success.

The runner emits a single path-free terminal record. Exit status 0 means
qualified or reached, 1 means admission refused, 2 means an observed PC
or RAM word differs from the expectation, 3 means the guest stopped,
4 means a budget expired, and 5 means a host error or invalid invocation.
A first guest stop includes its cause, PC, relevant address and, after a successful fetch, the opcode number. A refused KING data access also names the selected register, and a refused drive register write the last command byte and whether ATN was raised. The monotonic runtime
budget includes reset and is checked before each step. A separate
130-second process watchdog also covers admission and output. It exits with
status 4 if the invocation stalls, which can leave no terminal record.

`tools/check.sh` generates an original 1 MiB fixture and runs the same
admission and execution code with an independently calculated fixture
digest in a test build. It verifies that the default build rejects the
fixture and that the test build rejects a one-byte modification. The test
build also demonstrates reproducible results across cold resets and
distinguishes wrong RAM, a first guest stop, and attempt exhaustion.
The maintainer runner gate also includes an authored register-jump reset
fixture, with a wrong-target control.

## Local firmware checkpoints

The no-media checkpoint is under [No-disc reset](#no-disc-reset). The source-only gate does not read firmware,
mount media, launch a frontend, or claim that retail software boots. Local runs use
the exact lawful input under the maintainer's approval recorded in AGENTS.md. Keep firmware identity, raw output, and captures in private local or
external storage; do not put private paths, firmware bytes, or captures in the
source tree or guest diagnostics.

Record each run before and after execution with its own record. The following
fields are required; leave a checkpoint pending until the input, predicate,
and attempt ceiling are fixed before execution.

### Stock reset

**Status: reached for the reset prefix (2026-12-16).** A local run matched the
pinned emulator reference through the first handler instruction, with the
predicate fixed before execution. That is reference agreement under emulator
conditions, without device behavior; the raw records stay private.

### No-disc reset

**Status: reached on Ovadrive (2026-12-17).** With blank backup memory and a
closed, empty drive, the stock boot reads the no-disc reply and its sense, sends
prevent/allow removal, reads that refusal and its sense, then keeps repeating a
command and sense exchange without a stop until the limit of 200,000,000
attempts. Two cold boots matched an expectation written beforehand. A build
whose no-disc status is changed to good never asks for sense and ends on another
drive command.

Limits of the claim: the program counter at the limit is only where the run is
cut; the command sent in the repeating cycle is not identified; a retry limit
past the attempt budget is not excluded; only dependence on the status byte is
shown, not on the sense key or code. The expectation comes from Ovadrive's own
run, not from a reference comparison, and this is not hardware evidence.

For a new qualification, use a separate run with media absent. Record the exact
initial CD/device state, including the drive's tray state and the controller's
media-presence/status state. Before running, agree on a finite attempt ceiling
and predeclare a revision-specific guest observation of the absent-media
response or wait path, including its guest PC and expected device access or
state. Do not infer a no-disc response from firmware identity alone.

Record:

| Field | Value |
| --- | --- |
| Firmware revision and private digest record | version 1.00, digest pinned in the runner |
| Media state and initial CD/device state | no disc, tray closed, bus free, drive registers 0, no sense |
| Ovadrive revision and reset/device map | private record; cold reset and the device map above |
| Attempt ceiling, fixed before execution | 200,000,000 |
| Absent-media event: guest PC and expected access/state | repeating command and sense exchange |
| Predicate reached | yes, twice; altered status does not reach it |
| Outcome: reached, first stop, or exhausted | reached, then exhausted as predeclared |
| Guest PC, relevant guest address, attempts, device state | cut at `0xFFF03AA8`, attempt 200,000,000, between two exchanges |
| Private evidence record | ignored local evidence and private planning |

The witness does not implement firmware-specific initialization, any disc or
drive command beyond the [empty CD drive](#empty-cd-drive), interrupt sources
other than those listed under [timer and interrupts](#timer-and-interrupts),
cycle-accurate timing, audio, or video output. Identify
any behavior needed for either predicate that falls outside this scope before
claiming the checkpoint result. The authored witness results are not evidence
for either firmware checkpoint.
