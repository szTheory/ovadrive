#!/bin/sh
set -eu

root=$(git rev-parse --show-toplevel)
cd "$root"

# A media or archive path is denied by default. Every rule prints one stable
# media-rule= token so a planted control can assert which rule fired, not just
# that the script exited non-zero.
media_rule() {
    printf 'media-rule=%s\n' "$1" >&2
    exit 1
}

case "${1:-}" in
    --index) [ "$#" -eq 1 ] ;;
    --history)
        [ "$#" -eq 2 ]
        revision=$(git rev-parse --verify --end-of-options "$2^{commit}")
        if [ "$(git rev-parse --is-shallow-repository)" != false ]; then
            printf '%s\n' 'The public history check requires a full checkout.' >&2
            exit 1
        fi
        ;;
    *) printf '%s\n' "Usage: $0 --index | --history <commit>" >&2; exit 2 ;;
esac

set -- "$@" ':(top,icase).planning' ':(top,icase).local' ':(top,icase).gsd'
mode=$1
shift
if [ "$mode" = --index ]; then
    blocked=$(git ls-files -- "$@")
else
    shift
    blocked=$(git log --full-history -1 --format=%H "$revision" -- "$@")
fi

if [ -n "$blocked" ]; then
    printf '%s\n' 'Public Git contains a reserved private path (.planning, .local or .gsd).' >&2
    exit 1
fi

# A frame, a recording, a raw capture, a derived record, a log, a VRAM dump or a
# palette dump is firmware-derived output. It belongs under the ignored private
# tree, never in public Git. The only exception is one exact authored fixture
# path; a directory or suffix prefix would let a capture hide behind it. The
# history branch reads added paths only, so its cost stays proportional to the
# commits that touched these suffixes rather than every blob.
#
# Record and log rules match the names this project actually derives (the stock
# observer's record, the release evidence) rather than every *.txt/*.log: a
# blanket rule would reject LICENSE.txt, CMakeLists.txt or ordinary notes.
# Raw state keeps its own unambiguous suffixes.
authored='tests/fixtures/authored-control.ppm'
set -- \
    ':(top,icase)*.png' ':(top,icase)*.jpg' ':(top,icase)*.jpeg' \
    ':(top,icase)*.gif' ':(top,icase)*.webp' ':(top,icase)*.bmp' \
    ':(top,icase)*.tif' ':(top,icase)*.tiff' ':(top,icase)*.ico' \
    ':(top,icase)*.ppm' ':(top,icase)*.pgm' ':(top,icase)*.pnm' \
    ':(top,icase)*.avif' ':(top,icase)*.heic' ':(top,icase)*.jxl' \
    ':(top,icase)*.svg' ':(top,icase)*.tga' ':(top,icase)*.dds' \
    ':(top,icase)*.mkv' ':(top,icase)*.webm' ':(top,icase)*.mp4' \
    ':(top,icase)*.avi' ':(top,icase)*.mov' ':(top,icase)*.m4v' \
    ':(top,icase)*.mpg' ':(top,icase)*.mpeg' \
    ':(top,icase)*.raw' ':(top,icase)*.pcm' ':(top,icase)*.wav' \
    ':(top,icase)*.flac' ':(top,icase)*.m4a' ':(top,icase)*.ogg' \
    ':(top,icase)*.opus' ':(top,icase)*.aac' ':(top,icase)*.mp3' \
    ':(top,icase)*.aiff' \
    ':(top,icase)*stock*.txt' ':(top,icase)*stock*.log' \
    ':(top,icase)*record*.txt' ':(top,icase)*record*.log' \
    ':(top,icase)*evidence*.txt' ':(top,icase)*evidence*.log' \
    ':(top,icase)*.vram' ':(top,icase)*.pal'
if [ "$mode" = --index ]; then
    captures=$(git ls-files -- "$@" ":(top,exclude)$authored")
else
    captures=$(git log --full-history --diff-filter=A --name-only \
        --pretty=format: "$revision" -- "$@" ":(top,exclude)$authored")
fi

if [ -n "$captures" ]; then
    printf '%s\n' 'Public Git contains a capture image, video, raw file or derived record outside authored fixtures.' >&2
    exit 1
fi

# Media and archive names are denied by default: a ROM image, disc image or the
# exact firmware file must not enter public Git even at zero bytes. The exact
# firmware name is checked first so it reports its own token rather than the
# broader suffix rule. History reads added paths only, so its cost stays
# proportional to the commits that touched these suffixes.
set -- \
    ':(top,icase)*.bin' ':(top,icase)*.cue' ':(top,icase)*.iso' \
    ':(top,icase)*.rom' ':(top,icase)*.chd' ':(top,icase)*.m3u' \
    ':(top,icase)*.pcfx' ':(top,icase)*.img'
if [ "$mode" = --index ]; then
    exact_media=$(git ls-files -- ':(top,icase)pcfx.rom')
    media_names=$(git ls-files -- "$@")
else
    exact_media=$(git log --full-history --diff-filter=A --name-only \
        --pretty=format: "$revision" -- ':(top,icase)pcfx.rom')
    media_names=$(git log --full-history --diff-filter=A --name-only \
        --pretty=format: "$revision" -- "$@")
fi
[ -z "$exact_media" ] || media_rule pcfx-rom
[ -z "$media_names" ] || media_rule media-suffix

# Inline captures on the index only: the image data-URI prefix at any length,
# or the base64 preamble followed by at least 128 base64 characters. A bare
# base64 run is handled by its own 512-character rule below, and a hex digest
# passes by design, so authored text and hashes are not false positives. History
# content and binary blobs are not scanned. The literals are split so this
# script's own source never matches.
if [ "$mode" = --index ]; then
    uri='data:'
    base64_preamble=';base''64,'
    content_pattern="${uri}image/|${base64_preamble}[A-Za-z0-9+/=]{128,}"
    inline=$(git grep --cached -I -l -E -e "$content_pattern" -- \
        ":(top,exclude)$authored" || true)
    if [ -n "$inline" ]; then
        printf '%s\n' 'Public Git contains an inline data-URI image or a long base64 blob.' >&2
        exit 1
    fi
fi

# Renamed raw images and smuggled blobs are rejected by content on the index
# only: a partially staged tree can hide media, so these rules read the index
# blob, never the working-tree file. The order is fixed so a specific signature
# is always reported before the generic binary rule: size, boot magic, CD001,
# then archive magic and members (added below), then binary. The bare-base64
# scan runs last, after the per-file loop.
if [ "$mode" = --index ]; then
    scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-public-tree.XXXXXX")
    cleanup() {
        [ -z "${scratch:-}" ] || rm -rf "$scratch"
    }
    trap cleanup EXIT
    trap 'cleanup; exit 129' HUP
    trap 'cleanup; exit 130' INT
    trap 'cleanup; exit 143' TERM

    blob=$scratch/blob
    for f in $(git ls-files); do
        [ "$f" = "$authored" ] && continue
        size=$(git cat-file -s ":$f")
        git cat-file blob ":$f" >"$blob"
        # The exact 1 MiB firmware size is the large-blob boundary.
        [ "$size" -lt 1048576 ] || media_rule large-blob
        # Boot magic only at offset 0; a mention elsewhere is authored text.
        [ "$(dd if="$blob" bs=1 count=8 2>/dev/null)" != 'OVABOOT1' ] ||
            media_rule boot-magic
        # The three ISO 9660 primary-volume-descriptor offsets.
        for offset in 32769 37649 37657; do
            [ "$(dd if="$blob" bs=1 skip="$offset" count=5 2>/dev/null)" != 'CD001' ] ||
                media_rule cd001
        done
        # The generic binary rule runs last so a tar header's NUL bytes cannot
        # mask the specific archive token added below.
        if dd if="$blob" bs=8192 count=1 2>/dev/null | od -An -tx1 |
            grep -q ' 00'; then
            media_rule binary
        fi
    done

    # A bare base64 run of 512 or more characters with no data-URI preamble.
    # Two 255-character chunks plus two characters are required because the
    # regex engine rejects a {512,} repetition; 511 characters pass by design,
    # as does a 64-character hex digest.
    base64_run='[A-Za-z0-9+/=]{255}[A-Za-z0-9+/=]{255}[A-Za-z0-9+/=]{2,}'
    bare_base64=$(git grep --cached -I -l -E -e "$base64_run" -- \
        ":(top,exclude)$authored" || true)
    if [ -n "$bare_base64" ]; then
        media_rule base64
    fi
fi
