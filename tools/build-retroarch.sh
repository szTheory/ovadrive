#!/bin/sh
# Build the pinned RetroArch for the CI capture job (tools/retroarch-capture.py).
# RetroArch is GPL-3.0: it is run as a separate program in CI and is never
# packaged, published or vendored.
set -eu

# RetroArch v1.22.2
commit=69a4f0ea1e8aaf442ae4858f2e7f2b31a1776576

if [ "$#" -ne 1 ]; then
    printf '%s\n' 'usage: sh tools/build-retroarch.sh OUTPUT_DIR' >&2
    exit 2
fi
mkdir -p "$1"
out=$(CDPATH='' cd "$1" && pwd -P)

scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-retroarch.XXXXXX")
trap 'rm -rf "$scratch"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

cd "$scratch"
git init -q
git fetch -q --depth 1 https://github.com/libretro/RetroArch "$commit"
git checkout -q FETCH_HEAD
test "$(git rev-parse HEAD)" = "$commit"

# SDL2 with its dummy drivers, the FFmpeg recorder and the test input driver.
./configure --enable-sdl2 --enable-ffmpeg --enable-test_drivers \
    --disable-x11 --disable-wayland --disable-kms --disable-egl \
    --disable-opengl --disable-vulkan --disable-qt --disable-alsa \
    --disable-pulse --disable-jack --disable-oss --disable-udev \
    --disable-networking --disable-discord --disable-cheevos \
    >"$out/configure.log" 2>&1 || {
    tail -n 40 "$out/configure.log" >&2
    exit 1
}
make -j"$(getconf _NPROCESSORS_ONLN)" >"$out/make.log" 2>&1 || {
    tail -n 60 "$out/make.log" >&2
    exit 1
}
cp retroarch "$out/retroarch"
cp COPYING "$out/COPYING"
printf '%s\n' "$commit" >"$out/commit"
