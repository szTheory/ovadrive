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
reachable history. Hooks can be bypassed. Require the Actions job when
configuring branch protection. Review staged content and package contents as
well, since a path check cannot recognize private material copied to an
ordinary source file or log. Use explicit package inputs.

Keep machine-specific assets in ignored local directories or external storage.
The source-only clone contains everything needed to run the source gate.
