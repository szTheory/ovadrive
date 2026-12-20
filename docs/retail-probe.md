# Retail probe

The retail probe is the only way a private retail run may speak. It starts with
admission and reports a rung, counts, PC categories and derived properties; it
never prints the authorized title, a path, a hash, a byte or a frame. The
authorized title, its image and every raw capture stay in ignored local storage.
This document defines the record, the rung ladder, the redaction rule and the
stop rule.

## Record

`tools/video-probe --retail-admit <cue>` admits one cue through the shipped
parser (`ovadrive_media_open`) and prints one of two fixed shapes. It needs no
BIOS and starts no guest.

Admitted:

```text
probe=retail
rung=loads
outcome=admitted
sectors=<count>
```

Refused:

```text
probe=retail
rung=none
outcome=rejected-admission
refusal=<typed token>
```

`sectors` is the physical sector count of the admitted image, a derived count
and not a byte. `refusal` is one of the typed, path-free tokens in
[media-admission.md](media-admission.md); the expected first blocker for a
multi-track retail cue is `disc-multitrack`. Any argument shape other than
`--retail-admit <cue>` prints `outcome=host-error reason=usage` and exits with
the host-error status.

## Rung ladder

The retail record reports the highest rung reached, never a boolean:

```text
loads -> boots -> first-scene -> input -> sustain -> audio
```

- `loads` — the parser admitted the cue.
- `boots` — the guest completed a frame.
- `first-scene` — the stable-frame predicate held on the composed frame.
- `input` — an observed input-driven change.
- `sustain` — a bounded run past the first scene (v0.6).
- `audio` — an observed audio outcome (v0.6).

A rung is claimed only when two runs agree. `rung=none` with
`outcome=rejected-admission` is the honest admission-time record.

## Redaction rule

The retail mode emits only a rung, counts, PC categories and derived
properties. It must not emit the authorized title, a cue or image path, a file
name, a digest or hash, a raw byte, a frame, a pixel word, or a raw program
counter. A typed refusal token is the only free-form string it may carry.

## Admission-first stop rule

Run admission first. If the parser refuses, record the exact typed token and
the smallest proposed fix, and stop: do not spend a boot run on the same
refusal, because the refusal cannot change between runs. Only an admitted cue
may reach the boot rung. This phase records the multi-track blocker; it does not
implement a multi-track admission fix.

## Private records

Private run records and captures are private runtime outputs under `.local/`;
they are never tracked, packaged or copied into notes. Tracked prose says "the
authorized title" and carries typed tokens only. The authority record and the
run records live under gitignored `.planning/` and `.local/` paths.

## Cleared adapter

`--retail-admit` and any later `--retail-run` start from a cleared adapter
(`memset` then `media.view.fd = -1`) before the first open, because
`ovadrive_media_close` closes the descriptor it owns and a zeroed struct without
that assignment would close descriptor 0. The mode closes the adapter before it
returns.
