# Retail probe

The retail probe is the only way a private retail run may speak. It starts with
admission and reports a rung, counts, PC categories and derived properties; it
never prints <authorized-title>, a path, a hash, a byte or a frame. The
<authorized-title>, its image and every raw capture stay in ignored local storage.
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
[media-admission.md](media-admission.md); Phase 21 admits the retail-shaped
grammar, so an unknown directive is the typed `disc-unknown-directive` and an
audio-only cue is `disc-mode-audio`. Any argument shape other than
`--retail-admit <cue>` prints `outcome=host-error reason=usage` and exits with
the host-error status. A syntactically valid three-argument call whose second
argument is not a `.cue` path is treated as the cue path and refused with the
typed media token `disc-not-cue`, not the usage line.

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
properties. It must not emit <authorized-title>, a cue or image path, a file
name, a digest or hash, a raw byte, a frame, a pixel word, or a raw program
counter. A typed refusal token is the only free-form string it may carry.

## Admission-first stop rule

Run admission first. If the parser refuses, record the exact typed token and
the smallest proposed fix, and stop: do not spend a boot run on the same
refusal, because the refusal cannot change between runs. Only an admitted cue
may reach the boot rung. This phase records the typed admission blocker the
authorized cue actually produced, and implements no admission fix.

## Private records

Private run records and captures are private runtime outputs under `.local/`;
they are never tracked, packaged or copied into notes. Tracked prose says "the
<authorized-title>" and carries typed tokens only. The authority record and the
run records live under gitignored `.planning/` and `.local/` paths.

## Cleared adapter

`--retail-admit` and any later `--retail-run` start from a cleared adapter
(`memset` then `media.view.fd = -1`) before the first open, because
`ovadrive_media_close` closes the descriptor it owns and a zeroed struct without
that assignment would close descriptor 0. The mode closes the adapter before it
returns.

## Authority record

No retail probe starts without a dated, scoped authority record under
gitignored `.planning/`, separate from the standing BIOS approval. The record
names one title, one format and region, one host, one bounded run and the
lawful-media confirmation, and it carries `image=present`, an absolute `cue=`,
the cue's `image-sha256=`, a created `record-dir=`, `deck=not-authorized`,
`publishing=not-authorized` and `bios-approval=separate-2026-12-16`. An absent
image writes no record. The record may name the title because it is private; no
tracked file may.

The stop rule follows from the record: admission runs first, and a typed
refusal ends the probe for that run. The v0.5 record is historical: the
authorized cue was then refused before the multi-track check with
`disc-malformed` (an unrecognized first directive), `highest-rung=none`,
`phase=explicitly-partial`. Phase 21 admits the retail-shaped grammar (quoted
spaced `FILE` names, metadata before the first `FILE`, multiple `FILE` entries,
track numbers beyond `01`, `INDEX 00` and a second `TRACK`), so that v0.5
`disc-malformed` outcome no longer describes the parser. The v0.5 token
`disc-multitrack` is retired; an unknown directive is now refused with
`disc-unknown-directive`. The refusal is not retried as a boot run.

## Private evidence

Private run records, captures and raw output are private runtime outputs under
`.local/` and are never tracked, packaged, published or quoted in notes.
Tracked prose says only "<authorized-title>" and carries typed tokens,
counts and derived properties. The real-value privacy scan reads the authority
record at run time and fails if the title, image directory or digest appears in
a tracked file; a planted control proves the scan can fail.

## Historical exposure

Commits `96492a9` and `0e867d4` on `main` are the known historical exposure of
the `<authorized-title>` value. The current tree is redacted: every occurrence is the
typed placeholder `<authorized-title>`, and no tracked file carries the value.
The two commits remain in history; rewriting history is out of scope for this
phase. The v0.6 replay scan reads the private authority record at run time and
reports only counts, typed tokens and outcomes.

