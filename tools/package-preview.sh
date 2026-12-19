#!/bin/sh
set -eu

if [ "$#" -ne 1 ]; then
    printf '%s\n' 'usage: sh tools/package-preview.sh OUTPUT_DIR' >&2
    exit 2
fi

os=$(uname -s)
arch=$(uname -m)
if [ "$os/$arch" != 'Linux/x86_64' ]; then
    printf '%s\n' 'The preview package requires a Linux x86-64 host.' >&2
    exit 1
fi

root=$(git rev-parse --show-toplevel)
cd "$root"
if [ -n "$(git status --porcelain)" ]; then
    printf '%s\n' 'The preview package requires a clean source revision.' >&2
    exit 1
fi

out_path=$1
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
    printf '%s\n' 'OUTPUT_DIR must name a new directory.' >&2
    exit 2
fi
if [ -z "$out_parent" ]; then
    out_parent=/
fi
mkdir -p "$out_parent"
out_parent=$(CDPATH='' cd "$out_parent" && pwd -P)
out_dir=$out_parent/$out_name
if [ -e "$out_dir" ] || [ -L "$out_dir" ]; then
    printf 'The preview output directory already exists: %s\n' "$out_dir" >&2
    printf '%s\n' 'Choose a fresh OUTPUT_DIR so the verified artifact set is published together.' >&2
    exit 1
fi
archive_name=ovadrive-preview-linux-x86_64.tar.gz

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-preview.XXXXXX")
publish=
cleanup() {
    if [ -n "${publish:-}" ]; then
        rm -rf "$publish"
    fi
    if [ -n "${scratch:-}" ]; then
        rm -rf "$scratch"
    fi
}
trap cleanup EXIT
trap 'cleanup; exit 129' HUP
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM

stage=$scratch/stage
install=$scratch/installed
work=$scratch/work
archive_path=$scratch/$archive_name
mkdir -p "$stage" "$install" "$work"

cc_command=${CC:-cc}
if ! command -v "$cc_command" >/dev/null 2>&1; then
    printf '%s\n' 'The preview package requires a C11 compiler (cc).' >&2
    exit 1
fi

# One tracked version source, validated before it reaches sed or a compiler
# flag. The define is one quoted word; OVADRIVE_VERSION has no compiled default.
version=$(sed -n '1p' VERSION)
printf '%s\n' "$version" | grep -Eq '^[0-9]+\.[0-9]+(\.[0-9]+)?$' || {
    printf '%s\n' 'VERSION must hold MAJOR.MINOR[.PATCH] for OVADRIVE_VERSION.' >&2
    exit 1
}
version_define="-DOVADRIVE_VERSION=\"$version\""

"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror \
    -fPIC -shared -Wl,-z,defs -Isrc -Ithird_party/libretro "$version_define" \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c src/pcfx_diagnostic.c src/ovadrive_libretro.c \
    -o "$stage/ovadrive_libretro.so"
"$cc_command" -std=c11 -Wall -Wextra -Wpedantic -Werror \
    -Isrc -Itests -Ithird_party/libretro "$version_define" \
    tests/installed_preview.c -ldl -o "$work/installed-preview"

# Generate the installed info file from the tracked template. The placeholder
# must be gone; a surviving placeholder means the substitution failed.
sed "s/@VERSION@/$version/" packaging/ovadrive_libretro.info.in \
    > "$stage/ovadrive_libretro.info"
! grep -Fq '@VERSION@' "$stage/ovadrive_libretro.info" || {
    printf '%s\n' 'The generated info file kept the version placeholder.' >&2
    exit 1
}
"$work/installed-preview" --write-fixture diagnostic "$stage/diagnostic.ovd"
"$work/installed-preview" --write-fixture seam "$stage/seam.ovm"
"$work/installed-preview" --write-fixture seam-control "$stage/seam-control.ovm"
cp docs/pc-fx-preview.md "$stage/README.md"
cp LICENSE "$stage/LICENSE"
awk 'NR <= 28 { print }' third_party/libretro/libretro.h \
    > "$stage/LIBRETRO-MIT.txt"
chmod 0755 "$stage"
chmod 0644 "$stage"/*

expected_members=$(printf '%s\n' \
    LIBRETRO-MIT.txt LICENSE README.md diagnostic.ovd seam-control.ovm \
    seam.ovm ovadrive_libretro.info ovadrive_libretro.so | LC_ALL=C sort)
staged_members=$(find "$stage" -mindepth 1 -maxdepth 1 -type f \
    -print | sed 's|.*/||' | LC_ALL=C sort)
staged_count=$(find "$stage" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d ' ')
if [ "$staged_count" != 8 ] || [ "$staged_members" != "$expected_members" ]; then
    printf '%s\n' 'The staged package does not match the eight-file allowlist.' >&2
    exit 1
fi

tar -czf "$archive_path" -C "$stage" \
    ovadrive_libretro.so ovadrive_libretro.info diagnostic.ovd \
    seam.ovm seam-control.ovm README.md LICENSE LIBRETRO-MIT.txt
tar -tvzf "$archive_path" > "$scratch/archive-verbose"
if ! awk 'NF > 0 && substr($1, 1, 1) == "-" { print $NF; next }
          { exit 1 }' "$scratch/archive-verbose" \
    > "$scratch/archive-regulars"; then
    printf '%s\n' 'The archive contains a non-regular member.' >&2
    exit 1
fi
LC_ALL=C sort "$scratch/archive-regulars" > "$scratch/archive-members"
if [ "$(wc -l < "$scratch/archive-members" | tr -d ' ')" != 8 ] ||
   [ "$(cat "$scratch/archive-members")" != "$expected_members" ]; then
    printf '%s\n' 'The archive members do not match the eight-file allowlist.' >&2
    exit 1
fi

tar -xzf "$archive_path" -C "$install"
if [ "$(find "$install" -mindepth 1 -maxdepth 1 -type f | wc -l | tr -d ' ')" != 8 ] ||
   [ -n "$(find "$install" -mindepth 1 -maxdepth 1 ! -type f -print)" ]; then
    printf '%s\n' 'The extracted install does not contain eight regular files.' >&2
    exit 1
fi

(
    cd "$work"
    ./installed-preview --smoke \
        "$install/ovadrive_libretro.so" \
        "$install/ovadrive_libretro.info" \
        "$install/diagnostic.ovd" \
        "$install/seam.ovm" \
        "$install/seam-control.ovm"
)

sed 's/^corename = "Ovadrive"$/corename = "Mismatch"/' \
    "$install/ovadrive_libretro.info" > "$scratch/mismatch.info"
if cmp -s "$install/ovadrive_libretro.info" "$scratch/mismatch.info"; then
    printf '%s\n' 'Could not create the metadata mismatch control.' >&2
    exit 1
fi
if (
    cd "$work"
    ./installed-preview --smoke \
        "$install/ovadrive_libretro.so" "$scratch/mismatch.info" \
        "$install/diagnostic.ovd" "$install/seam.ovm" \
        "$install/seam-control.ovm"
) > "$scratch/metadata-negative.log" 2>&1; then
    printf '%s\n' 'The metadata mismatch control unexpectedly passed.' >&2
    exit 1
fi
if ! grep -Fq 'metadata does not match the ABI and preview contract' \
    "$scratch/metadata-negative.log"; then
    printf '%s\n' 'The metadata mismatch control failed for an unexpected reason.' >&2
    exit 1
fi

# Core speed on an authored loop, with the host load around the run.
"$cc_command" -std=c11 -O2 -Wall -Wextra -Wpedantic -Werror -Isrc \
    src/pcfx_machine.c src/pcfx_adpcm.c src/pcfx_video.c tools/machine-speed.c \
    -o "$work/machine-speed"
load_before=$(awk '{ print $1 }' /proc/loadavg)
speed=$("$work/machine-speed" 5000)
load_after=$(awk '{ print $1 }' /proc/loadavg)
core_speed="Core speed (authored instruction loop on the machine, no frontend; not a game or firmware figure): $speed load-before=$load_before load-after=$load_after cpus=$(nproc)"
printf '%s\n' "$core_speed"

revision=$(git rev-parse HEAD)
compiler=$($cc_command --version | sed -n '1p')
image=unknown
if [ -r /etc/os-release ]; then
    image=$(awk -F= '$1 == "PRETTY_NAME" { gsub(/^"|"$/, "", $2); print $2; exit }' /etc/os-release)
fi
(cd "$scratch" && sha256sum "$archive_name" > "$archive_name.sha256")
digest=$(awk '{ print $1 }' "$scratch/$archive_name.sha256")
{
    printf 'Source revision: %s\n' "$revision"
    printf 'Runner OS/architecture: %s/%s\n' "$os" "$arch"
    printf 'Runner image: %s\n' "${image:-unknown}"
    printf 'Compiler: %s\n' "$compiler"
    printf 'Archive: %s\n' "$archive_name"
    printf 'Archive SHA-256: %s\n' "$digest"
    printf '%s\n' 'Verified scope: exact extracted package; eight regular members; ABI and metadata identity; authored diagnostic, 512x480 authored seam frame and its wrong-palette control fixtures; wrong-magic refusal; neutral and port-0 A video callbacks; 800 stereo PCM frames at 48 kHz; unload and deinit output suppression; metadata mismatch negative control.'
    printf '%s\n' "$core_speed"
    printf '%s\n' 'Frontend launch: not part of this smoke. Presented output: pending.'
    printf '%s\n' 'Steam Deck core selection, physical controls, presented video, audible sound and quit: pending.'
} > "$scratch/$archive_name.evidence.txt"

publish=$(mktemp -d "$out_parent/.ovadrive-preview-publish.XXXXXX")
publish_set=$publish/$out_name
mkdir "$publish_set"
cp "$archive_path" "$publish_set/$archive_name"
cp "$scratch/$archive_name.sha256" "$publish_set/$archive_name.sha256"
cp "$scratch/$archive_name.evidence.txt" "$publish_set/$archive_name.evidence.txt"
expected_publish_members=$(printf '%s\n' \
    "$archive_name" "$archive_name.sha256" "$archive_name.evidence.txt" | LC_ALL=C sort)
staged_publish_members=$(find "$publish_set" -mindepth 1 -maxdepth 1 -type f \
    -print | sed 's|.*/||' | LC_ALL=C sort)
staged_publish_count=$(find "$publish_set" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d ' ')
if [ "$staged_publish_count" != 3 ] ||
   [ "$staged_publish_members" != "$expected_publish_members" ]; then
    printf '%s\n' 'The staged preview output does not contain the complete three-file set.' >&2
    exit 1
fi

if ! mv -T --no-clobber "$publish_set" "$out_dir"; then
    printf 'Could not publish the complete preview output directory: %s\n' "$out_dir" >&2
    exit 1
fi
if [ -e "$publish_set" ] || [ -L "$publish_set" ]; then
    printf 'The preview output directory appeared during publication; no files were replaced: %s\n' \
        "$out_dir" >&2
    exit 1
fi
published_members=$(find "$out_dir" -mindepth 1 -maxdepth 1 -type f \
    -print | sed 's|.*/||' | LC_ALL=C sort)
published_count=$(find "$out_dir" -mindepth 1 -maxdepth 1 -print | wc -l | tr -d ' ')
if [ "$published_count" != 3 ] || [ "$published_members" != "$expected_publish_members" ]; then
    printf 'The published preview output is incomplete: %s\n' "$out_dir" >&2
    exit 1
fi
rmdir "$publish"
publish=

printf 'Created %s/%s\n' "$out_dir" "$archive_name"
printf 'SHA-256 %s\n' "$digest"
