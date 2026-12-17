# Maintainer workflow

After cloning, run `git config core.hooksPath .githooks` once. Run
`tools/check.sh` locally. GitHub Actions runs the same gate from a full
source checkout. Add the implementation's checks to this entry point when
they become available.

To build the Linux x86-64 preview from a clean checkout, run
`sh tools/package-preview.sh dist/preview`. The command publishes the archive,
checksum and evidence together after smoke checks pass; `OUTPUT_DIR` must not
already exist.

The hooks and CI reject reserved private paths in the source index and
reachable history. Hooks can be bypassed, so configure branch protection on
`main` to require the `required` check.

`tools/machine-speed.c` times the machine on an authored instruction loop and
prints how many times real time it ran: build it with `-std=c11 -O2 -Isrc`
beside the three machine sources and run `machine-speed MILLISECONDS`, in guest
time. Packaging runs it and records the line with the host load. It is not a
game or firmware figure, and no gate fails on its value.

Pull requests and releases also run the packaged core in a headless RetroArch,
built from a pinned commit by `tools/build-retroarch.sh`, and judge the
recording with `tools/retroarch-capture.py`: a press and release of A must show
in the video and in the pitch of the square wave. It uses dummy display and
audio drivers, so it is not evidence of anything seen or heard on a real host.
RetroArch is GPL-3.0; CI runs it and never packages it.

Pull requests run on Linux only. The `Platforms` workflow runs the same gate
on macOS and Windows weekly when `main` has changed, and on manual dispatch;
dispatch it on a branch that changes platform-specific code. A Linux pass is
not evidence for macOS or Windows. To release, dispatch the `Release`
workflow: it creates a draft only after Linux, the RetroArch capture, macOS and Windows
pass.

Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.

The publish job runs `tools/publish-release.sh`, which checks the downloaded
checksum and evidence before anything else. The workflow's `dry_run` input
defaults to true and creates nothing; clear it, on `main`, to create the draft.
