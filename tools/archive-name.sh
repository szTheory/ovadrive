#!/bin/sh
# The one version-and-platform archive name.
#
# Usage: archive-name.sh [--platform PLATFORM]
#
# Sources tools/version.sh for the version grammar and reader, validates the
# first VERSION line, and prints exactly
# `ovadrive-preview-<version>-<platform>.tar.gz`. The only supported platform
# is linux-x86_64; anything else fails with `archive-name=platform`. Nothing
# else is printed and no second version source is read.
set -eu

script_dir=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$script_dir/.." && pwd)

platform=linux-x86_64
while [ "$#" -gt 0 ]; do
    case $1 in
        --platform)
            [ "$#" -ge 2 ] || {
                printf 'archive-name=platform\n' >&2
                exit 1
            }
            platform=$2
            shift 2
            ;;
        --platform=*)
            platform=${1#--platform=}
            shift
            ;;
        *)
            printf 'archive-name=usage\n' >&2
            exit 1
            ;;
    esac
done

case $platform in
    linux-x86_64) ;;
    *)
        printf 'archive-name=platform\n' >&2
        exit 1
        ;;
esac

. "$script_dir/version.sh"
version=$(version_read "$root")
printf '%s\n' "$version" | grep -Eq "$ovadrive_version_regex" || {
    printf 'archive-name=version\n' >&2
    exit 1
}

printf 'ovadrive-preview-%s-%s.tar.gz\n' "$version" "$platform"
