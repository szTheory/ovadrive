# Release rehearsal

The durable record of the v0.4 release rehearsal. The maintainer merges or
pushes the v0.4 work to `main` and dispatches the `Release` workflow with
`tag=v0.4` and `dry_run=true`; this record carries the run's tested revision,
artifact digest, environment, scope and per-job durations forward, because the
`release-preview` artifact and its evidence file expire.

## Record

The block is filled in this order. `pending` marks a field the rehearsal has
not observed yet.

```text
Status: dispatched
Dispatch: tag=v0.4 dry_run=true ref=main
Tag source: not applicable
Tested revision: 4116100f890ca08bf6ca752f0e1902da8d1d5f66
Archive SHA-256: fd592790e0aeb9e18ce9f67fc04b82bc714af7aa6ee81fc917d1ef506c84c6a9
Environment: Linux/x86_64; Ubuntu 26.04.1 LTS; cc (Ubuntu 15.2.0-16ubuntu1) 15.2.0
Scope: exact extracted package; eight regular members; ABI and metadata identity; authored diagnostic, 512x480 authored seam frame and its wrong-palette control fixtures; wrong-magic refusal; neutral and port-0 A video callbacks; 800 stereo PCM frames at 48 kHz; unload and deinit output suppression; metadata mismatch negative control.
Run: https://github.com/szTheory/ovadrive/actions/runs/50505370882
Draft created: none
REL-02: maintainer-gated
Release draft: not applicable
Publish run: none
Checksum: not run
Capture: not run
```

## Fields

`Status` is the close state: `pending dispatch` before the maintainer acts,
`dispatched` for a recorded run, or `unverified` for an explicit un-dispatched
close. `Dispatch` repeats the inputs the maintainer is asked to use and never
changes. `Tag source` distinguishes a tag the maintainer pushed (`pushed`) from
one `gh` created from the dispatched target (`created by gh`); a dry-run exits
before `gh`, so a dry-run that created no tag and pushed none records
`not applicable`. `Tested revision`, `Archive SHA-256`, `Environment` and
`Scope` are copied verbatim from the downloaded `release-preview` artifact's
evidence file, which records the source revision, runner image, compiler,
archive digest and verified scope; the artifact expires, so the values are
copied here and never linked. `Run` is the Actions run URL. `Draft created`
records that the dry-run created nothing (`none`). `REL-02` states the publish
outcome as `published`, `draft`, `verification-failed` or `maintainer-gated`,
never a silent skip. `Release draft` records `gh release view v0.4 --json
isDraft`, so a draft release is never recorded as published. `Publish run`,
`Checksum` and `Capture` record the REL-02 checks when a publish is dispatched:
the publish run URL, the result of `sha256sum -c` on the downloaded artifact,
and the headless capture job's result.

## Job durations

Replace this placeholder with one line per job, in run order, computed from the
job start and completion timestamps:

```text
Job: linux 86s
Job: platforms / changed 2s
Job: platforms / gate (windows-latest, gcc) 61s
Job: platforms / gate (macos-latest, cc) 88s
Job: retroarch / capture 43s
Job: publish 6s
Job: run total 145s
```

## Close states

The record closes in exactly one state, and each names `REL-01` literally:

- A recorded green dry-run on `main` with no draft: the run's `head_branch` is
  `main`, its conclusion is `success`, every job passed, and the release list
  holds no `v0.4` entry in any state. `Status: dispatched`.
- An explicit unverified close that names the run or states dispatch was
  unavailable: `Status: unverified` with the sentence
  `REL-01 unverified; no claim of completion.` No completion is claimed.

A green dry-run that creates a draft, a run whose `head_branch` is not `main`,
or a run whose conclusion is not `success` is not a passing close.

## Commands

Read the run and its jobs:

```sh
gh run list --repo szTheory/ovadrive --workflow release.yml --limit 1 \
  --json databaseId,headSha,headBranch,url,status,conclusion,createdAt
gh run view <run-id> --repo szTheory/ovadrive --json jobs \
  --jq '.jobs[] | [.name,.started_at,.completed_at,.conclusion] | @tsv'
```

Read the release list and the draft state:

```sh
gh release list --repo szTheory/ovadrive --json tagName,isDraft,isPrerelease \
  --jq '.[] | [.tagName,.isDraft,.isPrerelease] | @tsv'
gh release view v0.4 --json isDraft
```

The per-job duration recipe is the `gh api .../jobs` block in
[maintainer-workflow.md](maintainer-workflow.md); it is not duplicated here.

## Limits

A draft creation is not a published release. A dry-run creates no tag and no
draft, so a green dry-run proves the pipeline wiring, not a published artifact.
This record makes no playable, real-host or physical-device claim: presented
video, audible sound, frontend launch and Steam Deck behavior remain unobserved.
It carries no private path, firmware-derived byte, frame or capture; only plain
Markdown and the evidence values above.
