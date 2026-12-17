# Ovadrive

- Use portable C. Keep the machine clock, bus, cartridge, input, video and
  audio independent of wall time, UI and host adapters. Share the machine
  across native consumers and libretro.
- Keep firmware, cartridges, saves, machine paths, individual library
  inventories, logs and captures in ignored local or external storage. Use
  original redistributable fixtures and establish source and asset rights
  individually. Review staged material and package contents.
- The maintainer has given standing approval (2026-12-16) to run their local,
  qualified BIOS in Ovadrive and the pinned reference whenever development
  needs it, within the bounded attempt and time limits of the runner
  (200,000,000 attempts and 120 seconds per run since 2026-12-17). Report
  only addresses, opcode numbers and outcomes. A stop on a refused KING
  data-port access may also report the selected KING register number. A stop on
  a refused CD drive write may also report the drive command number and the ATN
  signal bit (approved 2026-12-17). Report no other guest value. Do not dump, disassemble or copy firmware bytes. Keep the
  bytes and raw logs in `.local/`; never
  commit, push or package them. Retail media and Deck work are not covered.
- Use the [maintainer workflow](docs/maintainer-workflow.md). If an authorized
  planning checkout is available, keep OpenGSD source commits disabled for
  planning and use its separate save command at workflow checkpoints.
- Run bounded tests in the background by default. Give refusals and the first
  guest stop path-free diagnostics. Distinguish guest progress, frame/PCM
  callbacks, actual frontend launch and observed play. Retain an authored
  positive control and a meaningful negative control.
- Use one canonical local gate in CI. Verify the actual installed package and
  record the tested revision, artifact digest, environment and scope.
- In C, make ownership, lengths, state validity and clock units explicit. Use
  fixed-width guest data, explicit endian conversion and checked arithmetic
  at serialization and media boundaries. Avoid unaligned casts, signed
  overflow and implicit host layout. Use instance-owned state and small
  dependency boundaries.
- As implementation lands, run strict compiler diagnostics and static analysis
  on the local/PR path. Use sanitizers, deterministic properties, targeted
  mutation controls and bounded fuzzing for distinct failure classes. Turn
  minimized failures into cheap normal regressions. Measure the actual CI
  critical path before adding caches, parallel jobs or larger matrices.
- Each time CI runs, look for bottlenecks, checks that no longer earn their
  cost and ways to fail sooner. Fix a lesson at once or record it in planning
  as a seed or todo.
- Treat media and serialized state as untrusted inputs. Bound memory and guest
  execution, validate before applying changes, and preserve the active
  session on failed loads where the API promises it. Keep host access outside
  guest logic. Prefer small, flat dependencies; review licenses, provenance,
  maintenance and update cost for copied code and dependencies.
- Start verification at the cheapest useful seam. Use one-off probes for
  one-off questions, put recurring controls in CI, and leave physical or
  subjective checks for a real host when needed. Name disposable containers,
  images and volumes for the project and remove task-owned resources after use.
