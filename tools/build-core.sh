#!/bin/sh
# Build the host libretro core, its generated .info and the authored diagnostic
# fixture with one command.
#
# This is the only tracked script that owns the eight-source core list. The
# preview package and the canonical gate call this script instead of repeating
# the compile. Output defaults to build/core (under the ignored /build/ tree).
# The printed retroarch line names the generated diagnostic.ovd, so the command
# works on a clean checkout without the package script.
set -eu

root=$(git rev-parse --show-toplevel)
cd "$root"

# build_rule NAME: fail closed with a stable, path-free diagnostic so a caller
# or planted control can assert which rule fired.
build_rule() {
    printf 'build-rule=%s\n' "$1" >&2
    exit 1
}

out_path=${1:-build/core}
case "$out_path" in
    /*) ;;
    *) out_path=$root/$out_path ;;
esac
while [ "$out_path" != / ] && [ "${out_path%/}" != "$out_path" ]; do
    out_path=${out_path%/}
done
out_name=${out_path##*/}
out_parent=${out_path%/*}
if [ -z "$out_name" ] || [ "$out_name" = . ] || [ "$out_name" = .. ]; then
    printf '%s\n' 'OUTPUT_DIR must name a directory.' >&2
    exit 2
fi
if [ -z "$out_parent" ]; then
    out_parent=/
fi
mkdir -p "$out_parent"
out_parent=$(CDPATH='' cd "$out_parent" && pwd -P)
out_dir=$out_parent/$out_name
mkdir -p "$out_dir"

os=$(uname -s)
case "$os" in
    Darwin)
        ext=dylib
        link_flags=-Wl,-undefined,error
        ;;
    Linux)
        ext=so
        link_flags=-Wl,-z,defs
        ;;
    *)
        build_rule unsupported-os
        ;;
esac

cc_command=${CC:-cc}
if ! command -v "$cc_command" >/dev/null 2>&1; then
    build_rule compiler
fi

# One tracked version source: the grammar and the OVADRIVE_VERSION define are
# built by tools/version.sh. Read only when the file is present so a missing
# VERSION reaches the rule below instead of aborting under set -eu.
. tools/version.sh
version=
if [ -r VERSION ]; then
    version=$(version_read "$root")
fi
printf '%s\n' "$version" |
    grep -Eq "$ovadrive_version_regex" ||
    build_rule version
version_define=$(version_define_word "$root")

# The one core source list. A missing member fails closed before any compile.
core_sources='src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_disc.c src/ovadrive_media.c src/ovadrive_sha256.c src/pcfx_diagnostic.c src/ovadrive_libretro.c'
for source in $core_sources; do
    [ -f "$source" ] || build_rule missing-source
done

core_path=$out_dir/ovadrive_libretro.$ext
info_path=$out_dir/ovadrive_libretro.info
fixture_path=$out_dir/diagnostic.ovd
core_tmp=$out_dir/.ovadrive_libretro.$ext.tmp.$$
info_tmp=$out_dir/.ovadrive_libretro.info.tmp.$$
fixture_tmp=$out_dir/.diagnostic.ovd.tmp.$$
fixture_src=$out_dir/.diagnostic-fixture-$$.c
fixture_bin=$out_dir/.diagnostic-fixture-$$
cleanup() {
    rm -f "$core_tmp" "$info_tmp" "$fixture_tmp" "$fixture_src" "$fixture_bin"
}
trap cleanup EXIT
trap 'cleanup; exit 129' HUP
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

# Compile the shared core. On failure no partial core is left in place: the
# temporary output is removed by the EXIT trap and the final name never appears.
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
    -fPIC -shared "$link_flags" -Isrc -Ithird_party/libretro "$version_define" \
    $core_sources -o "$core_tmp"
mv "$core_tmp" "$core_path"

# Generate the info file from the tracked template. A surviving placeholder
# means the substitution failed; remove it and fail closed.
sed "s/@VERSION@/$version/" packaging/ovadrive_libretro.info.in >"$info_tmp"
! grep -Fq '@VERSION@' "$info_tmp" || {
    build_rule placeholder
}
mv "$info_tmp" "$info_path"

# Generate the authored diagnostic fixture the printed launch line names. The
# generator includes the same tracked builder the witnesses use, so the fixture
# bytes have one source of truth. Write to a temporary name and move only when
# the generator completes, so a failure leaves no partial fixture.
cat >"$fixture_src" <<'EOF'
#include <stdio.h>

#include "authored_track.h"

int main(void)
{
    uint8_t bytes[AUTHORED_TRACK_SIZE];

    authored_track_build(bytes);
    return fwrite(bytes, 1U, AUTHORED_TRACK_SIZE, stdout) == AUTHORED_TRACK_SIZE
               ? 0
               : 1;
}
EOF
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Itests \
    "$fixture_src" -o "$fixture_bin"
"$fixture_bin" >"$fixture_tmp"
mv "$fixture_tmp" "$fixture_path"

printf 'retroarch -L "%s" "%s"\n' "$core_path" "$fixture_path"
