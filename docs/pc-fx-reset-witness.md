# PC-FX Reset Witness

`tools/check.sh` runs a source-only V810 reset witness. It builds an original
1 MiB ROM image in test-owned memory, resets the internal machine at
`0xfffffff0`, fetches through the PC-FX ROM window, executes the documented
instruction subset, and observes a RAM marker through the checked machine
interface.

## Witness scope

The machine implements two bus windows: 2 MiB RAM at `0x00000000` through
`0x001fffff`, and a borrowed, immutable 1 MiB ROM span at `0xfff00000` through
`0xffffffff`. ROM admission requires a non-null pointer and exactly 1 MiB;
rejected admission leaves an active instance intact. Reset clears RAM, sets
the PC to `0xfffffff0`, initializes all general registers to zero, and keeps
r0 hardwired to zero.

The reset witness and the register-jump runner fixture exercise `JR`, `MOVHI`,
`MOVEA`, `ST.W`, and `JMP`. The machine also decodes further instructions used
by the authored disc diagnostic. Those are outside this document's claims and
are not stated here to match the V810 encodings. Instruction
halfwords and RAM words are assembled explicitly in little-endian order.
`JR` uses the current PC plus a signed, even 26-bit displacement. `MOVHI`
adds its unsigned immediate shifted left by 16. `MOVEA` adds a signed 16-bit
immediate. `JMP` is a two-byte instruction that sets the PC to the reg1 value
with bit 0 cleared and changes no register or flag. `ST.W` adds a signed displacement, clears the low two effective
address bits, validates the complete four-byte RAM span, and then stores.
Fetches must be even, and an extended instruction must fit entirely within a
single mapped window before its second halfword is read. ROM writes, unsupported
opcodes, and unmapped fetches stop at the first fault. A failing instruction
does not change the guest PC, registers, or RAM.

The test fixture is authored project code, not copied or downloaded media. Its
literal reset halfwords encode `JR -0xf0` (`0xabff`, `0xff10`). The target
instructions form `0x1233ffff` in r1, form `0x00008007` in r2, then store the
word at `0x00008000`; the bus aligns the effective address `0x00008001` down
to that word boundary. The independent test oracle is the literal
`0x1233ffff`, not a value returned by the instruction builder. The marker is
checked only after a successful step.

An instruction attempt is one call to `pcfx_machine_step`, including a call
whose fetch, decode, or data access faults. Attempts are host-budget units and
are not V810 cycles or elapsed time. The positive witness reaches its marker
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
the same portable C machine as the authored witnesses and libretro.

```sh
cc -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c tools/firmware-runner.c -o /path/to/local/firmware-runner
```

After separately authorizing the exact lawful local input, qualify it with
`firmware-runner --qualify "$firmware_path"`. This opens a regular file,
validates the 1 MiB size and SHA-256, and exits before guest reset. The
expected digest is
`4b44ccf5d84cc83daa2e6a2bee00fdafa14eb58bdf5859e96d8861a891675417`.
[Mednafen PC-FX firmware documentation](https://mednafen.github.io/documentation/pcfx.html#Section_firmware_bios)

For an authorized guest run, use
`firmware-runner --run "$firmware_path" ATTEMPTS MILLISECONDS NEXT_PC RAM_ADDRESS EXPECTED_WORD`.
Each run revalidates the exact buffer passed to the machine, clears guest
state at cold reset, and starts without device callbacks. Numbers accept
decimal or `0x` hexadecimal. Supply 1 to 10,000,000 instruction attempts
and 1 to 5,000 milliseconds. Use an even next PC and a word-aligned RAM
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
A first guest stop includes its cause, PC, relevant address and, for an unsupported instruction, the opcode number. The monotonic runtime
budget includes reset and is checked before each step. A separate
10-second process watchdog also covers admission and output. It exits with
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

Both checkpoints are **pending**. The source-only gate does not read firmware,
mount media, launch a frontend, or claim that retail software boots. Run either
checkpoint only after separately authorizing access to the exact lawful local
input. Keep firmware identity, raw output, and captures in private local or
external storage; do not put private paths, firmware bytes, or captures in the
source tree or guest diagnostics.

Record each run before and after execution with its own record. The following
fields are required; leave a checkpoint pending until the input, predicate,
and attempt ceiling are fixed before execution.

### Stock reset

**Status: pending.** The input record must identify the locally held firmware
revision and digest, its lawful source, the Ovadrive source revision, and the
reset PC and mapped reset ROM used. Before running, agree on a finite
instruction-attempt ceiling and identify one revision-specific first
initialization event by guest PC and expected guest access or state. The event
must be fixed before execution so the result is independently observable.

Record:

| Field | Value |
| --- | --- |
| Firmware revision and private digest record | Pending local input |
| Lawful source and access authority | Pending separate authorization |
| Ovadrive revision and reset map | Pending run record |
| Attempt ceiling, fixed before execution | Pending agreement |
| First initialization event: guest PC and expected access/state | Pending source-based predicate |
| Predicate reached | Pending |
| Outcome: reached, first stop, or exhausted | Pending |
| Guest PC, relevant guest address, attempts | Pending |
| Private evidence record | Pending private destination |

### No-disc reset

**Status: pending.** Use a separate run with media absent. Record the exact
initial CD/device state, including the drive's tray state and the controller's
media-presence/status state. Before running, agree on a finite attempt ceiling
and predeclare a revision-specific guest observation of the absent-media
response or wait path, including its guest PC and expected device access or
state. Do not infer a no-disc response from firmware identity alone.

Record:

| Field | Value |
| --- | --- |
| Firmware revision and private digest record | Pending local input |
| Media state and initial CD/device state | Pending explicit no-media setup |
| Ovadrive revision and reset/device map | Pending run record |
| Attempt ceiling, fixed before execution | Pending agreement |
| Absent-media event: guest PC and expected access/state | Pending source-based predicate |
| Predicate reached | Pending |
| Outcome: reached, first stop, or exhausted | Pending |
| Guest PC, relevant guest address, attempts, device state | Pending |
| Private evidence record | Pending private destination |

The witness does not implement firmware-specific initialization, the CD
controller, media responses, interrupts, cycle timing, audio, or video. Identify
any behavior needed for either predicate that falls outside this scope before
claiming the checkpoint result. The authored witness results are not evidence
for either pending firmware checkpoint.
