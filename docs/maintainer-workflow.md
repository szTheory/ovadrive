# Maintainer workflow

After cloning, run `git config core.hooksPath .githooks` once. Run
`tools/check.sh` locally. GitHub Actions runs the same gate from a full
source checkout. Add the implementation's checks to this entry point when
they become available.

## Gate baseline

Measured on one host: Darwin 25.6.0 arm64 with Apple clang 21.0.0
(clang-2100.1.1.101). Wall time is host- and load-dependent, so only the
same-host pair below is a comparison; the hosted durations are separate.

| Measure | Before | After |
|---------|--------|-------|
| Revision | `aeb6910` (15-01 baseline) | `bc08627` (compile-once and version stage) |
| Gate total (wrapper run) | 110,067 ms | 44,282 ms (`stage=total elapsed-ms=44282`) |
| Compiler invocations | 100 | 120 |
| Core-source compiles (source-file count) | 267 | 31 |
| Pass set | 678 | 682 |

The wrapper pair logs each `cc`/`clang` invocation; because it adds a shell
exec per invocation, its total is the controlled comparison, not the gate's
own wall time. The gate prints its own `stage=total elapsed-ms=<n>` line
immediately before the unchanged final line. Reproduce the measurement with:

```sh
mkdir -p /tmp/ovadrive-wrappers
printf '%s\n' '#!/bin/sh' 'printf "%s\n" "$*" >> "$COMPILER_LOG"' 'exec cc "$@"' >/tmp/ovadrive-wrappers/cc
printf '%s\n' '#!/bin/sh' 'printf "%s\n" "$*" >> "$COMPILER_LOG"' 'exec clang "$@"' >/tmp/ovadrive-wrappers/clang
chmod +x /tmp/ovadrive-wrappers/cc /tmp/ovadrive-wrappers/clang
rm -f /tmp/ovadrive-cc.log
COMPILER_LOG=/tmp/ovadrive-cc.log CC=/tmp/ovadrive-wrappers/cc CLANG=/tmp/ovadrive-wrappers/clang tools/check.sh
```

The same host produced 57,845 ms at `d154c18` (after the compile refactor,
before the version stage); the spread against 44,282 ms is host load, not a
code change. The historical 88.9 s / 92-invocation figure was measured on a
different host before Phases 12-14 and is kept as a historical reference, not
a comparison point.

### Hosted critical path

Read from the Actions API; no push was performed for this record.

| Run | Branch | Date | Critical job | Job duration | Run total |
|-----|--------|------|--------------|--------------|-----------|
| 50149279787 | fix/no-ram-word | 2026-12-17 | retroarch / capture (private-paths equal) | 39 s (39 s) | 52 s |
| 50149517568 | main | 2026-12-17 | retroarch / capture | 53 s (private-paths 43 s) | 64 s |

Both runs predate Phases 12-14 and ran on a faster hosted runner than the
local host, so their durations are recorded beside the local numbers, not
compared as a speedup. Reproduce with:

```sh
gh api repos/szTheory/ovadrive/actions/runs/50149279787/jobs --jq '.jobs[] | [.name,.started_at,.completed_at] | @tsv'
gh api repos/szTheory/ovadrive/actions/runs/50149517568/jobs --jq '.jobs[] | [.name,.started_at,.completed_at] | @tsv'
```

A current-branch hosted measurement requires a maintainer source-only push
that Phase 15 does not perform. **Fresh hosted run: maintainer-gated.**

To build the Linux x86-64 preview from a clean checkout, run
`sh tools/package-preview.sh dist/preview`. The command publishes the archive,
checksum and evidence together after smoke checks pass; `OUTPUT_DIR` must not
already exist.

The archive name is the one helper's: `tools/archive-name.sh` reads `VERSION`
and prints `ovadrive-preview-<version>-linux-x86_64.tar.gz`. The package, the
publish step, the capture and both workflow uploads consume that helper or a
glob, so no second literal can drift. `tools/deterministic-archive.py` writes a
byte-sorted tar whose members are numeric-owner 0/0 with an epoch mtime in an
unnamed, zero-timestamp gzip stream (the `gzip -n` equivalent); the release
workflow builds the package twice into `dist/preview-a` and `dist/preview-b`
and compares the `.sha256` files. `tools/check-archive-name.sh` fails a second
literal offline in both gates.

release-please writes the version into the annotated `x-release-please` places
of `RELEASE-NOTES.md` in the release pull request, and the download command
there composes the filename from the `version=` line. In
`tools/check-release-notes.sh`, `notes-updatable` and `notes-archive-name`
refuse anything the updater would miss or damage, and `notes-version` still
refuses notes left at another version. `tests/release_flow_witness.sh` applies a
local copy of the updater rule to the notes; it is not hosted evidence.

## Host core build and fast checks

Build the host core and its generated `.info` with one command:

```sh
sh tools/build-core.sh build/core
```

The script owns the one tracked eight-source core list, generates the authored
`diagnostic.ovd` fixture from the tracked builder, and prints the exact
`retroarch -L "<abs core>" "<abs diagnostic.ovd>"` line to use. `tools/check-fast.sh`
is the local positive-only fast path: public-tree, version, release-notes,
`sh -n` and `-fsyntax-only`, with no compile, link or planted controls.
`tools/check.sh` remains the canonical gate.

The [docs/content-contract.md](content-contract.md) records the Phase 19d
frontend contract, the migration sites and the firmware digest policy. It is
the upstream input for the Phase 19d migration, not a description of the
current core.

The version axes are stated there too: `VERSION` is the package version and is `0.6.0`, so the v0.6 milestone tag and the package version coincide. The `v0.1`-`v0.4` tags remain source milestones whose downloadable packages reported their own versions; for those milestones the tag is not the package version.

The hooks and CI reject reserved private paths in the source index and
reachable history. Hooks can be bypassed, so configure branch protection on
`main` to require the `required` check.

## Branch protection

`main`'s policy is tracked in `.github/rulesets/main.json`: deletion and
non-fast-forward pushes are blocked, exactly one required status context
(`required`) must pass on the exact head, there are no bypass actors, and the
only allowed merge method is `merge`. `tools/check-ruleset.sh` validates the
file offline in both gates, so a weakened policy fails before any GitHub call.

Apply the policy with an idempotent script:

```sh
sh tools/apply-ruleset.sh --check   # read-only: ruleset=ok or a typed drift
sh tools/apply-ruleset.sh --apply   # create, or update the same ruleset id
```

`--check` makes no write call. It compares the live name, target, enforcement,
bypass actors, ref condition, required context, strict-status-checks policy,
deletion, non-fast-forward and merge method to the tracked file, and it reports
`ruleset=drift reason=context-not-posted` when `required` has not run on `main`.
`--apply` refuses `context-never-posted` for the same reason, so apply only after
the check has posted once. Both modes validate the tracked file with
`tools/check-ruleset.sh` before any GitHub call, and passing both `--check` and
`--apply` is a usage error.

The repository still carries classic branch protection. `--apply` refuses
`classic-protection-present` and never deletes it unless `--replace-classic` is
passed. The migration order is: let `required` post, run `--check`, then
`--apply --replace-classic`; that writes the ruleset, re-reads and verifies it,
and only then deletes classic protection, so a failed write never leaves `main`
unprotected. The live apply is a landing checkpoint, not a local gate.

The tracked policy allows merge commits only. The requirement's "squash merge"
wording is superseded by the project's established flow: v0.5 landed through
two-parent merge commits, and the stacked phases keep their history, so the
landing pull request is merged with a merge commit. The ruleset does not enable
squash or rebase.

## Pull-request title and release auto-merge

A pull request must carry a Conventional-Commit title. The `title` job in
`public-history.yml` accepts the types `feat`, `fix`, `docs`, `style`,
`refactor`, `perf`, `test`, `build`, `ci`, `chore` and `revert`, an optional
parenthesized scope, an optional `!` and a colon, a space and a non-empty
subject. The job is listed in the `required` aggregator's `needs`, so the one
required context covers it. On a push to `main` there is no pull-request title,
so the job prints a no-op and exits 0 rather than reporting `skipped`; a
`skipped` need would fail the aggregator.

The title check makes the change legible at review time; it does not by itself
make the release history parseable. The ruleset allows merge commits only, so a
merged pull request's subject is `Merge pull request #N ...`, which
release-please's conventional-changelog parser skips; release-please parses the
merged commits, not the pull-request title. Whether to parse pull-request titles
or allow squash merge is a Phase 25 follow-up.

A release pull request auto-merges only after the required check passes on its
exact head SHA. The `release-automerge` job runs only for a pull request whose
head ref is exactly `release-please--branches--main`, and it merges with
`gh pr merge --auto --merge --match-head-commit "<head sha>" "<number>"`. The
`--match-head-commit` pins the SHA that passed; a moving ref cannot merge a
different commit. It is not a required check, so it stays out of
`required.needs`.

`tools/check-ci-required.sh` lints the aggregator so the one-required-check
invariant cannot drift. It runs in both gates and is typed: a violation prints
`ci-rule=<name>` and exits 1. It discovers both `*.yml` and `*.yaml` workflows,
treats block and flow-style `pull_request` and `pull_request_target` triggers
alike, and accepts job IDs containing letters, digits, underscores and hyphens.
The rules are:

- the `required` job exists, uses `if: always()`, and its run fails on any
  non-`success` need (`ci-rule=non-success-need`);
- every aggregator job joins `required.needs` unless a job-level
  `# ci-required-exempt: <reason>` comment sits immediately above its key
  (`ci-rule=missing-need`);
- a non-aggregator workflow that triggers on `pull_request` carries a
  workflow-level `# ci-required-exempt: <reason>` marker at column 0, because
  its jobs are intentionally not in the aggregator's `needs`
  (`ci-rule=missing-need`);
- `continue-on-error: true` never appears on the required path
  (`ci-rule=continue-on-error`);
- every job in every `pull_request` workflow has `timeout-minutes`, and a job
  that calls a local reusable workflow is followed so the called workflow's own
  jobs are checked too (`ci-rule=missing-timeout`);
- the aggregator's own `pull_request` trigger has no `paths` or `paths-ignore`
  (`ci-rule=path-filter`).

The `platforms.yml` workflow carries
`# ci-required-exempt: platform-gate-runs-weekly-and-before-release` because it
is a scheduled and reusable workflow, not a pull-request job in the aggregator.
The marker covers the `needs` rule only: its jobs still need timeouts, and its
existing `paths` filter is allowed because the path-filter rule is scoped to the
aggregator's own trigger.

## Release-please

`release-please-config.json` is a minimal manifest config with exactly one
package, `.`: `release-type: simple`, `version-file: VERSION`,
`include-v-in-tag: true`, `draft: true` and `force-tag-creation: true`. Its one
`extra-files` entry is `RELEASE-NOTES.md`, so the release pull request carries
the new version into the reviewed release body. The `.info` template and the
`-D` version define stay excluded: they are generated at build time and must not
be rewritten by the release pull request. The top-level `bootstrap-sha` is the
`v0.5.1` commit
(`71cd59965086eb3bb9832dcdbb116d960697d4d1`), so the v0.6 work is in range.

`.release-please-manifest.json` names the last released version and is compared
to `VERSION` by the validator, so the two cannot disagree. The manifest was
seeded at `0.5.0` as bootstrap, which made the first release-please version
`0.6.0`; that seed is history, and the live value now tracks `VERSION`.
`.github/workflows/release-please.yml` runs on every push to `main`, opens or
updates exactly one release pull request, and does not publish; the `Release`
workflow moves that draft to a verified prerelease and then promotes it. It is
the only release mechanism.

The workflow pins `googleapis/release-please-action` to the reviewed v4.4.1
release commit `5c625bfb5d1ff62eadeeb3772007f7f66fdcf071`, never a tag or
branch. The action is Apache-2.0; its update cost is a version bump when a new
v4 release lands, reviewed as one pinned-SHA change. This phase adds one pinned
GitHub Action, not a package-manager dependency; the rest of the release tooling
is POSIX shell and Python 3 standard library.

The action opens its pull request with `RELEASE_PLEASE_TOKEN`, a fine-grained
PAT with `contents: write` and `pull-requests: write`; `github.token` is the
fallback when the secret is unset. A release PR opened with the workflow
`GITHUB_TOKEN` does not trigger `pull_request` workflows, so the required check
and auto-merge would never run. **Live follow-up:** create the
`RELEASE_PLEASE_TOKEN` secret; until then the fallback keeps the job running but
does not trigger the PR workflows.

`tools/check-release-config.sh` validates the config, manifest and workflow
offline in both gates, so a second package, a wrong key, an `extra-files` list
other than that one entry, a manifest that disagrees with `VERSION`, a missing token input, a wrongly named
job, a moving action or an unpinned trigger fails before any GitHub call.
`tests/release_flow_witness.sh` plants one defect per rule and asserts the typed
`release-config-rule=<name>` that fired.

## Unattended release train

A merge to `main` starts the release train with no manual dispatch. The
`Release please` workflow opens or updates the release pull request; when that
pull request merges, `Release please` runs again and completes on `main`. The
`Release` workflow listens for `workflow_run` with `workflows: ["Release
please"]`, `types: [completed]` and `branches: [main]`. A completed run that is
not a success, or a branch other than `main`, is a typed no-op
(`release=skipped-trigger`); the train never retargets another ref.

The branch filter matches a branch name in any repository, so a fork's `main`
passes it. The `resolve` job therefore also requires that the completed run was
a `push` in this repository, or that the run is a recovery dispatch
(`release-workflow=resolve-origin`). The repository also asks for approval
before any external contributor's workflow runs.

`tools/resolve-release.sh` resolves the release-please draft by its numeric id,
not by tag alone. It reads the releases list, finds the single draft whose
`tag_name` is `v$VERSION`, and prints `proceed`, `tag`, `sha`, `release_id`,
`release_state` and `dry_run` as one `key=value` block for the job outputs. It
then proves the exact commit before anything is checked out: the tag exists and
points at that commit (`release=no-tag`, `release=tag-moved`), the commit's own
`VERSION` equals the tag without its `v` (`release=tag-version-mismatch`), the
commit is an ancestor of `origin/main` (`release=not-on-main`), and no different
published release already targets that commit
(`release=commit-already-released`). Every refusal is read-only and typed; the
resolver never creates, moves or deletes a tag.

The resolved SHA is re-gated on Linux, macOS and Windows. The `linux` job runs
the canonical gate and builds the preview package; the `platforms` and
`retroarch` reusable workflows are called with `ref: ${{ needs.resolve.outputs.sha }}`
and check out exactly that commit. Each leg asserts `git rev-parse HEAD` equals
the requested ref before it runs any gate step and exports the actual SHA as a
`sha` output. The `verify-legs` job compares all three leg outputs to the
resolved SHA with `tools/verify-legs.sh`; a leg that checked out a different
commit prints `legs=<name>-sha` and fails, so the train cannot publish a commit
that was not gated.

`concurrency: release-${{ github.ref }}` with `cancel-in-progress: false`
serializes runs: a second merge waits for the first rather than cancelling a
half-finished release. The workflow-level permissions are read-only; the
`linux` job alone adds `id-token: write` and `attestations: write` for the
attestation step, and only the `publish` and `promote` jobs add
`contents: write`, adopting the `release` environment.

The `release` environment policy is tracked in `.github/environments/release.json`:
a custom branch policy restricted to `main`, no protected-branch allowance, and
no required reviewers. Apply or compare it idempotently:

```sh
sh tools/apply-release-environment.sh --check   # read-only: ok or a typed drift
sh tools/apply-release-environment.sh --apply   # create/update and reconcile to main
```

`--check` makes no write call and reports `release-environment=drift reason=<typed>`
for a missing environment, a non-`main` branch policy or a required-reviewer
rule. `--apply` validates the tracked policy offline, updates the environment,
reconciles the branch policies to exactly `main`, and re-runs the check. The
live apply is a landing checkpoint, not a local gate.

A published latest tag is an unchanged no-op (`release=unchanged`) that writes
nothing; a published prerelease re-run resolves as `published-prerelease` and
does not re-upload. The recovery `workflow_dispatch` takes `tag`, `sha` and
`release_id`, refuses any ref but `refs/heads/main` (`release=refused-ref`) and
refuses a release that is already published (`release=already-published`); it
exists only to recover a run, never as the normal path.

### Publish, verify and promote

A merge to `main` produces the prerelease with no manual step. The `publish`
job runs only after `verify-legs`, under the `release` environment, and moves the
release-please draft by its numeric id. `tools/publish-release.sh` with
`ACTION=publish` validates the downloaded three-file set against `GITHUB_SHA`,
runs the one version axis, reads the release by id, and refuses a state, tag or
target-SHA mismatch. A `draft` uploads each missing asset with
`POST /releases/$RELEASE_ID/assets?name=<name>` and `Content-Type:
application/octet-stream`; a same-named asset with a different digest is refused
`publish=asset-exists` before any write. The draft becomes a prerelease with
`draft: false`, `prerelease: true` and the REST string `make_latest: "false"`
(not a JSON boolean), with the fixed name `Ovadrive $TAG` and the reviewed
`RELEASE-NOTES.md` body.

After the write, the same action re-downloads the archive, checksum and evidence
by asset id into `dist/published`, runs the checksum file with `sha256sum -c`
(or `shasum -a 256 -c`), re-checks the evidence `Source revision`, and runs
`tools/verify-attestation.sh` on the archive. Only then does it print
`publish=verified digest=<sha>`; any failure prints a typed `publish=<rule>` and
exits 1 before the digest line. The `verify-published` job calls the RetroArch
capture on the `published-release` artifact — the bytes that were actually
published — with the resolved ref, so a bad build cannot become latest.

The `promote` job needs `verify-published` and is skipped on a dry run. It runs
`ACTION=promote`, re-downloads and re-verifies the bytes, compares the archive
digest to the `publish` job's `archive_digest`, refuses `publish=digest-changed`
on a mismatch, and only then sends `PATCH` with `prerelease: false` and the REST
string `make_latest: "true"` and prints `publish=promoted`. Clearing the
prerelease in the same write is required because GitHub will not mark a
prerelease as latest. Because `needs` makes
promotion unreachable until the capture passes, a failed check leaves the
release as a prerelease and the previous latest release untouched. A second run
of the same tag changes nothing: a published-latest re-run resolves as
`release=unchanged` and skips the publish job, and a published-prerelease
re-run re-verifies and promotes without re-uploading. The only way to move a
published prerelease to latest is the normal train's verify-then-promote path;
the recovery dispatch refuses an already-published release. A dry run
(`DRY_RUN=true`) performs the reads and the asset validation, prints
`publish=dry-run state=<state>` and writes nothing.

`tools/check-release-workflow.sh` lints the train's shape offline in both gates
with a stable `release-workflow=<rule>`: the `workflow_run` trigger, the three
dispatch inputs and the `dry_run` default, the concurrency group and
`cancel-in-progress: false`, a measured timeout on every job, a pinned or local
`uses:` only, a `ref` argument on every local reusable-workflow call, a
checked-out-SHA assertion in every job that checks out the release SHA,
read-only workflow-level permissions, no `continue-on-error`, and a `proceed`
decision that only the resolver makes. It also checks the publish chain:
`publish` needs the re-gate fan-in, `verify-published` captures the
`published-release` artifact on the resolved ref, `promote` needs the capture,
the publish and promote jobs adopt the `release` environment and alone hold
`contents: write`, a dry run cannot promote, the publish path verifies the
attestation before it reports the digest, and no create or clobber call exists.
`tests/release_train_witness.sh` proves the resolver and leg verifier with a stub
`gh` and scratch git repositories and plants one defect per wave-1 rule;
`tests/publish_train_witness.sh` proves the publish, re-download, verify and
promote path with a stub `gh` and plants one defect per publish rule.

The `linux` job attests the archive with `actions/attest-build-provenance`,
pinned to the reviewed v4.2.2 commit
`4d101475d8b20a2381f78447822ac1eab6504dd8` (MIT), with the subject path
`dist/preview-a/*.tar.gz`. Only that job grants `id-token: write` and
`attestations: write`, in addition to `contents: read`.
`tools/verify-attestation.sh` wraps `gh attestation verify` and prints
`attestation=ok`, `attestation=failed` or `attestation=missing`; the publish path
calls it on the downloaded bytes before promotion. This is one
pinned GitHub Action, not a package-manager dependency, and the rest of the
release tooling remains POSIX shell and Python 3 standard library. Its update
cost is a reviewed pinned-SHA bump when a new v4 release lands.

The release auto-merge in `public-history.yml` merges with the release pull
request title as the merge subject (`gh pr view --json title --jq .title` then
`gh pr merge --merge --subject "$subject"`), so the merge commit subject is
`chore(main): release X.Y.Z` and release-please can parse the merge that starts
the next release PR. It keeps `--match-head-commit` on the exact head SHA and
never squashes or rebases.

**Live activation follow-up.** The offline train is the deliverable; enabling it
end to end still needs the release-please PR-creation setting or the
`RELEASE_PLEASE_TOKEN` PAT, `allow_auto_merge`, and the ruleset apply that Phase
24 recorded as blocked. Until those are granted, a release is cut from a manual
Conventional release PR; the publish and promote jobs exist in the train but
cannot run under the missing `release` environment.
No new package-manager dependency is added; the only actions are the pinned
GitHub Actions already in the tree.

## One version axis

`tools/version.sh` is the single source of the version grammar
(`MAJOR.MINOR[.PATCH]`), the `-DOVADRIVE_VERSION` define and the reader. Every
caller sources it; the canonical gate's `version-source-single` check fails if
the grammar or the define literal appears in any other tracked shell script. The
build, the package and the checks all read the same `VERSION` line, so there is
no second place to edit.

`tools/check-version-axis.sh` proves the axis agrees: the tag equals
`v$VERSION`, `RELEASE-NOTES.md` names `VERSION`, and the top `CHANGELOG.md`
heading equals `VERSION`. The notes match accepts a version followed by a
sentence period but still rejects a version embedded in a longer number. The
changelog parser extracts the heading token generically and validates it with
the one grammar from `tools/version.sh`, so it carries no second version shape.
Each violation prints `version-axis=<rule>` and exits 1. An empty `--tag=` is a
usage error rather than a skipped comparison. Before the release PR the changelog
does not exist yet, so a missing changelog is a typed skip
(`version-axis=skipped no-changelog`) in the gate; at publish it is a failure
(`--require-changelog`), because the release PR creates the heading.

`tools/publish-release.sh` runs the axis check with the current tag and
`--require-changelog` before any release write, so a tag, notes or changelog
mismatch is refused before `gh release create`. The release title is the fixed
form `Ovadrive $TAG` and the body is the reviewed `RELEASE-NOTES.md`. The live
`0.6.0` `VERSION`, `CHANGELOG.md` and notes values were produced by the 0.6.0
release and now coincide; a later release updates them through its release PR.

`tools/machine-speed.c` prints how many times real time it ran: build it with
`-std=c11 -O2 -Isrc` beside the machine sources and run
`machine-speed MILLISECONDS`, in guest time. Packaging runs it and records the
line with the host load. It is not a game or firmware figure, and no gate fails
on its value.

Pull requests and releases also run the packaged core in a headless RetroArch,
built from a pinned commit by `tools/build-retroarch.sh`, and judge the
recording with `tools/retroarch-capture.py`: a press and release of Up — the
low-byte button the diagnostic renders — must show in the video and in the
pitch of the square wave. It uses dummy display and
audio drivers, so it is not evidence of anything seen or heard on a real host.
RetroArch is GPL-3.0; CI runs it and never packages it.

Pull requests run on Linux only. The `Platforms` workflow runs the same gate
on macOS and Windows weekly when `main` has changed, and on manual dispatch;
dispatch it on a branch that changes platform-specific code. A Linux pass is
not evidence for macOS or Windows. Releases run unattended: a completed
`Release please` run on `main` starts the `Release` train, which re-gates the
draft's exact commit on Linux, the RetroArch capture, macOS and Windows, then
publishes and promotes it. A `workflow_dispatch` is recovery only, never the
normal path; see "Publish, verify and promote" above.

Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.

The publish job runs `tools/publish-release.sh` by release id, which checks the
downloaded checksum and evidence before anything else and refuses a missing notes
file. It never creates a release: release-please owns the draft. For a `draft` it
uploads the three missing assets, sets the reviewed body and fixed title, and
moves the draft to a prerelease that is not latest; a same-named asset with a
different digest is refused `publish=asset-exists`. A published latest re-run
resolves as `release=unchanged` and skips the publish job, and the recovery
dispatch refuses an already-published release (`release=already-published`),
because a defect is a new version. The body is the tracked `RELEASE-NOTES.md`,
so the published wording
is the reviewed file rather than generated notes. The recovery dispatch's
`dry_run` input defaults to true, writes nothing and reports
`publish=dry-run state=<state>`; the normal `workflow_run` path publishes without
a manual step. The v0.4
rehearsal run and its close state are recorded in
[docs/release-rehearsal.md](release-rehearsal.md); read the run's job durations
with the `gh api .../jobs` recipe above rather than duplicating it here. The
one real Deck smoke of that preview artifact is recorded in
[docs/deck-smoke.md](deck-smoke.md); the receipt is `recorded` from Deck QA's
bounded offscreen run, with core-list visibility, visible output, audio and
physical controls still pending.
