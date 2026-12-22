#!/bin/sh
# Compare each re-gate leg's checked-out SHA to the resolved SHA.
#
# Reads EXPECTED (the resolved SHA), LINUX, PLATFORMS and RETROARCH (each leg's
# reported git rev-parse HEAD). Prints legs=ok only when all three equal
# EXPECTED; otherwise prints legs=<name>-sha to stderr and exits 1, so a leg
# that checked out a different commit can never pass the train.
set -eu

expected=${EXPECTED:-}

check_leg() {
    leg_name=$1
    leg_sha=$2
    if [ -z "$expected" ] || [ "$leg_sha" != "$expected" ]; then
        printf 'legs=%s-sha\n' "$leg_name" >&2
        exit 1
    fi
}

check_leg linux "${LINUX:-}"
check_leg platforms "${PLATFORMS:-}"
check_leg retroarch "${RETROARCH:-}"

printf 'legs=ok\n'
