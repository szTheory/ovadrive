#!/usr/bin/env python3
"""Build a deterministic tar.gz from a stage directory.

Usage: deterministic-archive.py STAGE_DIR OUTPUT_ARCHIVE MEMBER...

The archive is portable and reproducible: members are written in LC_ALL=C
(byte) order, every member is a regular file owned by numeric 0/0 with an
epoch mtime and mode 0644, and the gzip stream carries no file name and a zero
timestamp (the `gzip -n` equivalent). Only the Python standard library is used,
so the helper runs on Linux, macOS and Windows without host tar.

The output is written to a temporary file beside OUTPUT_ARCHIVE and moved into
place only after the archive is complete, so a failure leaves no partial
archive. A rule violation prints a stable `archive-rule=<name>` on stderr and
exits 1.
"""

import gzip
import os
import sys
import tarfile
import tempfile

MEMBERS_MODE = 0o644


def rule(name):
    sys.stderr.write("archive-rule=%s\n" % name)
    sys.exit(1)


def validate(stage, output, members):
    if not members:
        rule("no-members")
    if not os.path.isdir(stage):
        rule("stage")
    if os.path.lexists(output):
        rule("output-exists")
    for member in members:
        path = os.path.join(stage, member)
        if os.path.islink(path):
            rule("member-symlink")
        if not os.path.exists(path):
            rule("member-missing")
        if os.path.isdir(path):
            rule("member-directory")
        if not os.path.isfile(path):
            rule("member-not-regular")


def write_archive(stage, output, members):
    ordered = sorted(members, key=os.fsencode)
    parent = os.path.dirname(os.path.abspath(output)) or "."
    descriptor, temporary = tempfile.mkstemp(
        prefix=".deterministic-archive.", dir=parent)
    os.close(descriptor)
    try:
        with open(temporary, "wb") as raw:
            with gzip.GzipFile(filename="", mode="wb", fileobj=raw,
                               mtime=0, compresslevel=9) as compressed:
                with tarfile.TarFile(fileobj=compressed, mode="w",
                                     format=tarfile.USTAR_FORMAT) as archive:
                    for member in ordered:
                        path = os.path.join(stage, member)
                        info = tarfile.TarInfo(member)
                        info.size = os.path.getsize(path)
                        info.mtime = 0
                        info.uid = 0
                        info.gid = 0
                        info.uname = ""
                        info.gname = ""
                        info.mode = MEMBERS_MODE
                        info.type = tarfile.REGTYPE
                        with open(path, "rb") as handle:
                            archive.addfile(info, handle)
        os.replace(temporary, output)
    except BaseException:
        try:
            os.unlink(temporary)
        except OSError:
            pass
        raise


def main(argv):
    if len(argv) < 3:
        rule("usage")
    stage, output = argv[1], argv[2]
    members = argv[3:]
    validate(stage, output, members)
    write_archive(stage, output, members)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
