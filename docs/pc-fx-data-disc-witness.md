# PC-FX Data Disc and A/V Witness

This source-only witness sends one original data track through Ovadrive's
shared diagnostic machine and a minimal libretro host. It qualifies one bounded
READ(6), input-driven frame and stereo PCM output. It does not load firmware or
retail media, launch a frontend, or claim audible or visible presentation.

## Native consumer probe

The libfuturo probe was run on 2026-12-15 on Darwin arm64 with CMake 4.4.3
and Ninja, against libfuturo 0.2.0 at provider commit
`26ea86eb7ce4c1178e4a70a5e38b9ebac3cc2145`. A separate source consumer used
`add_subdirectory` and linked the public `libfuturo::libfuturo` alias. It
created and destroyed the synthetic positive-control profile `synthetic-v1`.
Creating `ovadrive-pcfx-v1` returned `LF_INVALID_ARGUMENT` and left the
instance null.

The source route configured a Release consumer with `BUILD_TESTING=OFF`, added
the provider as a subdirectory, and built against the public alias. The
installed route installed that provider prefix, moved it along with its
original source and build directories, then configured a fresh consumer with
`find_package(libfuturo 0.2.0 EXACT CONFIG REQUIRED)` and only the relocated
prefix in `CMAKE_PREFIX_PATH`. It produced the same synthetic positive control
and the same null-instance `LF_INVALID_ARGUMENT` for the missing Ovadrive
profile. The fresh configure could not use the original source, build, or
prefix paths. Both successful routes used the normal pinned provider source;
a preliminary offline-archive configure at
`267122b8bd8dad82707c10444bbf25eaa33f65a5` stopped because its pinned
Nesturbator source was absent. The probe's temporary files were removed, and
the original provider checkout and worktree changes were preserved.

The result establishes a provider link and dispatch path, not an Ovadrive
native profile. The public load request can represent one borrowed content
span once that profile exists. A stock-media route still needs a defined
firmware and media ownership contract, including how those spans are supplied
and kept alive. The profile also needs to map input, frame and PCM lifetimes
and decide when bounded guest work runs. Keep KING command, sector, delay, IRQ
and guest device effects inside the shared Ovadrive machine when building that
route.

## Shared machine and adapter mapping

`src/pcfx_machine.h` provides an instance-owned diagnostic with memory-backed
track admission, reset, a port-0 pad mask, bounded advancement and read-only
output snapshots. The diagnostic owns its authored 1 MiB ROM and copies an
admitted track. Track admission checks the pointer, exact extent and
`OVADRIVE` signature before replacing bytes; the libretro adapter builds a
candidate diagnostic and swaps it into the active slot only after admission
succeeds. A rejected replacement therefore leaves the running diagnostic
available. Rejection and first guest-stop messages contain status and guest
addresses only, with no host content path; the adapter uses the frontend log
interface when available and falls back to standard error.

The libretro adapter negotiates native-endian XRGB8888 before accepting a
game. Each active `retro_run` polls port 0, maps A, B, X, Y and Start to the
diagnostic's five pad bits, and advances at most two times with a ceiling of
50,000 successful guest instructions per advance. The second advance is used
only if the first reached the guest completion marker before producing a new
controller scan. This gives the initial run one completed scan while keeping
the output step bounded. A valid snapshot is sent synchronously to the video
callback with its declared dimensions and byte stride, and to the interleaved
stereo batch callback (or the single-sample callback when no batch callback is
registered). Unload and deinit destroy the diagnostic; a later run after
unload emits no frame or PCM.

The snapshot's pixel and PCM pointers are borrowed from the machine and remain
valid only until its next advance, reset, load or destroy call. A native
consumer must consume or copy each span before advancing again. Pad input is
supplied for each bounded advance, while the machine's guest-work counter
counts successful V810 instructions. Its 32-instruction first-data delay is
guest work, not elapsed time or CPU cycles. The diagnostic returns 800 stereo
PCM frames at 48 kHz for each completed output scan, matching a nominal 60 Hz
frame cadence. This is diagnostic scheduling, not a PC-FX video or guest clock
claim.

The authored guest enables the VCE backdrop through control bit 8 and writes
palette entry 0 as `Y8/U4/V4`, with neutral chroma `U=8`, `V=8`, and luma from
the pad mask plus the sector-integrity result. The narrow host renderer maps
that neutral-chroma case to opaque grayscale `0xFFYYYYYY`; it does not claim
general VCE chroma conversion. For audio, the guest writes a nonconstant square
wave with symmetric 5-bit endpoints and chooses the PSG frequency from the pad
value. The machine samples the waveform for each PCM frame and keeps its phase
between output packets, so adjacent frames can be checked for continuous,
non-constant output.

## Fixture and evidence limits

`tests/authored_track.h` creates a 4,096-byte, two-sector original fixture.
Sector 0 begins with the eight-byte `OVADRIVE` signature. Sector 1 is 2,048
bytes with `0x5a` at offset 73 and `0xc3` at offset 1,025. The guest submits
READ(6) for LBA 1, reads and acknowledges one sector, and completes status and
message phases. The independent sector sum is `0x011d`; changing the first
marked byte to `0x59` produces `0x011c` and a distinct guest-derived backdrop.
The control is small and deterministic; it is not a general disc format,
multi-track implementation, or stock boot path.

The machine witness observes the guest command, sector byte and acknowledgement
counts, completion marker, IRQ and handshake sequence, controller scan state,
palette-derived pixels and changing PSG samples, including the final
deasserted IRQ line after its KING mode-register acknowledgement.
`tests/libretro_witness.c` separately calls the public ABI and observes actual
callback invocations, dimensions, stride, all five buttons independently,
square-wave PCM packets, and exact output continuity against an uninterrupted
baseline after rejected replacement loads. These checks establish guest
progress and host callbacks. They do not establish that a real frontend
launched, displayed the frame, or played audible sound. Phase 3 owns those
frontend-launch and human-presentation checks.

## Focused RAINBOW follow-on

Use one small, original coded frame with a predeclared expected output region.
Record transfer progress, decoder state and composed output as separate
observations. Include a truncated-frame control that fails safely before
adding a motion workload. Review the coded format and fixture rights before
retaining the sample. This narrows the next decoder question without treating
the current backdrop witness as proof of RAINBOW transfer, decoding or
composition.

## Vendored ABI provenance

`third_party/libretro/libretro.h` is the unmodified canonical header from
[`libretro-common` commit `ae22debd425c33fe355ac2e51d9a140d7e8b3fa6`](https://github.com/libretro/libretro-common/blob/ae22debd425c33fe355ac2e51d9a140d7e8b3fa6/include/libretro.h).
Its SHA-256 is
`469b0fbe2919ca9f5372b48a94ff8af51f70ee00c364798ec70670ecf6b7f9da`.
The header's embedded MIT grant and 2010-2024 RetroArch copyright notice
remain at its beginning. Only this API header is vendored; the project does
not build or import the libretro-common library.
