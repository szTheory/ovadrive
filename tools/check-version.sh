#!/bin/sh
set -eu

# Enforce the one version source. Every rule prints a stable
# "version-rule=<name>" to stderr and exits 1, so a planted control can assert
# both the failure and which rule fired. An optional ROOT argument lets the
# gate run the same rules against a scratch tree.
# The grammar and the define live in one place. Resolve this script's directory
# before changing into ROOT, then source the helper by absolute path so a
# scratch ROOT needs no copy of it.
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
root=${1:-$(git rev-parse --show-toplevel)}
cd "$root"
. "$script_dir/version.sh"

rule() {
    printf 'version-rule=%s\n' "$1" >&2
    exit 1
}

# version-file: the first VERSION line is MAJOR.MINOR with optional PATCH.
version=$(version_read "$root")
version_require "$root"

# core-version: the core references the macro, carries the compile guard with
# its error, and keeps no compiled default or quoted version assignment.
grep -Fq 'OVADRIVE_VERSION' src/ovadrive_libretro.c &&
    grep -Fq '#ifndef OVADRIVE_VERSION' src/ovadrive_libretro.c &&
    grep -Fq '#error "OVADRIVE_VERSION must be defined' \
        src/ovadrive_libretro.c &&
    ! grep -Eq '#[[:space:]]*define[[:space:]]+OVADRIVE_VERSION' \
        src/ovadrive_libretro.c &&
    ! grep -Eq 'library_version[[:space:]]*=[[:space:]]*"' \
        src/ovadrive_libretro.c ||
    rule core-version

# info-template: exactly one quoted placeholder, on the display_version line,
# and no quoted token containing a digit-dot-digit value there. Every other
# metadata line is unexamined, so license = "Apache-2.0" is not a false
# failure.
[ "$(grep -o -F '@VERSION@' packaging/ovadrive_libretro.info.in |
    wc -l | tr -d ' ')" -eq 1 ] &&
    grep -Eq 'display_version[[:space:]]*=[[:space:]]*"[^"]*@VERSION@[^"]*"' \
        packaging/ovadrive_libretro.info.in &&
    ! grep -Eq 'display_version.*"[^"]*[0-9][0-9]*\.[0-9][0-9]*[^"]*"' \
        packaging/ovadrive_libretro.info.in ||
    rule info-template

# installed-version: the installed test references the macro and keeps no
# quoted literal version, including a v-prefixed one. The detector is a
# quoted-literal shape, not the grammar, so it carries no second copy of the
# one-source regex.
grep -Fq 'OVADRIVE_VERSION' tests/installed_preview.c &&
    ! grep -Eq '"[vV]?[0-9][0-9]*\.[0-9][0-9]*(\.[0-9][0-9]*)?"' tests/installed_preview.c ||
    rule installed-version

# package-version: the shared build references both the macro and the
# placeholder; the package script delegates to it.
grep -Fq 'OVADRIVE_VERSION' tools/build-core.sh &&
    grep -Fq '@VERSION@' tools/build-core.sh ||
    rule package-version

exit 0
