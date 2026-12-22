#!/bin/sh
# The one version source: the MAJOR.MINOR[.PATCH] grammar and the compiler
# define. Source this file; it defines:
#   ovadrive_version_regex   the grammar
#   ovadrive_define_prefix   the -D macro prefix (the define literal's one home)
#   version_read [ROOT]      the first VERSION line (empty when absent)
#   version_require [ROOT]   validate, or fail with version-rule=version-file
#   version_define_word [ROOT]  print the single quoted define word
# Sourcing prints nothing; only the functions below write to stdout.

ovadrive_version_regex='^[0-9]+\.[0-9]+(\.[0-9]+)?$'
ovadrive_define_prefix='-DOVADRIVE_VERSION='

# version_read [ROOT]: print the first VERSION line under ROOT (default .),
# or nothing when the file is absent. Never aborts under set -eu.
version_read() {
    version_read_root=${1:-.}
    sed -n '1p' "$version_read_root/VERSION" 2>/dev/null || :
}

# version_rule NAME: fail closed with a stable, path-free diagnostic.
version_rule() {
    printf 'version-rule=%s\n' "$1" >&2
    exit 1
}

# version_require [ROOT]: validate the first VERSION line against the grammar.
version_require() {
    version_require_value=$(version_read "${1:-.}")
    printf '%s\n' "$version_require_value" | grep -Eq "$ovadrive_version_regex" ||
        version_rule version-file
}

# version_define_word [ROOT]: print -DOVADRIVE_VERSION="<version>" as one word.
version_define_word() {
    version_require "${1:-.}"
    printf '%s"%s"\n' "$ovadrive_define_prefix" "$(version_read "${1:-.}")"
}
