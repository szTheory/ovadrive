#!/bin/sh
# Witness for the pull-request flow: the Conventional-Commit title check, the
# exact-head release auto-merge wiring and the required-aggregator lint.
#
# It needs no GitHub access. The title pattern is extracted from the workflow
# and exercised on the accepted and rejected forms; the title step's own body is
# run with a push event to prove the no-op; the auto-merge command and the SHA
# expression are asserted; and the lint is driven over planted scratch copies of
# the workflows so every typed rule fires.
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
workflows=$root/.github/workflows
aggregator=$workflows/public-history.yml
release=$workflows/release.yml
lint=$root/tools/check-ci-required.sh
scratch=$(mktemp -d "${TMPDIR:-/tmp}/ovadrive-ci-flow-witness.XXXXXX")
trap 'rm -rf "$scratch"' EXIT HUP INT TERM

fail() {
    printf 'ci-flow-witness: %s\n' "$1" >&2
    exit 1
}

pass() { printf 'pass %s\n' "$1"; }

# list_jobs FILE: the job names under jobs:, one per line.
list_jobs() {
    awk '
        /^jobs:$/ { injobs=1; next }
        injobs && /^[^ ]/ { injobs=0 }
        injobs && /^  [a-z0-9-]+:$/ {
            name=$0; sub(/^  /, "", name); sub(/:$/, "", name); print name
        }
    ' "$1"
}

# job_block FILE JOB: the job's lines, without the key, up to the next job.
job_block() {
    awk -v job="$2" '
        $0 == "  " job ":" { inblock=1; next }
        inblock && /^  [a-z0-9-]+:$/ { exit }
        inblock { print }
    ' "$1"
}

# The title pattern lives in one grep line; extract it so the witness tests the
# exact expression the workflow runs.
pattern=$(sed -n "s/.*grep -Eq -- '\(.*\)'.*/\1/p" "$aggregator")
[ -n "$pattern" ] || fail "the title pattern was not found in public-history.yml"

for title in \
    'feat(24): land v0.6' \
    'fix: correct the release notes' \
    'chore(main): release 0.6.0' \
    'feat!: break the API'; do
    printf '%s\n' "$title" | grep -Eq -- "$pattern" ||
        fail "the title pattern rejected a Conventional title: $title"
done
pass ci-title-accepts-conventional

for title in \
    'Update stuff' \
    'feat(24) land v0.6' \
    'feature: add a thing' \
    ''; do
    if printf '%s\n' "$title" | grep -Eq -- "$pattern"; then
        fail "the title pattern accepted a non-Conventional title: '$title'"
    fi
done
pass ci-title-rejects-non-conventional

# The title step's own body, extracted and run with a push event: it must exit 0
# without validating any title, so a push to main keeps the aggregator green.
title_body=$(awk '
    /^  title:$/ { intitle=1; next }
    intitle && /^  [a-z0-9-]+:$/ { exit }
    intitle && /^        run: \|$/ { inrun=1; next }
    inrun && /^          / { sub(/^          /, ""); print; next }
    inrun { exit }
' "$aggregator")
[ -n "$title_body" ] || fail "the title step body was not found"
if ! EVENT=push TITLE='not a conventional title' sh -c "$title_body" \
    >"$scratch/push.log" 2>&1; then
    cat "$scratch/push.log" >&2
    fail "the title step failed on a push event"
fi
EVENT=pull_request TITLE='feat: a valid title' sh -c "$title_body" \
    >"$scratch/pr.log" 2>&1 ||
    { cat "$scratch/pr.log" >&2; fail "the title step failed a valid title"; }
pass ci-title-push-noop

# The auto-merge wiring: exact head SHA, a merge commit, no moving ref, and the
# job is not a required check.
grep -Fq 'grep -Eq --' "$aggregator" || fail "the title grep does not pass --"
grep -Fq -- '--match-head-commit' "$aggregator" ||
    fail "the auto-merge command does not pin the head commit"
grep -Fq 'github.event.pull_request.head.sha' "$aggregator" ||
    fail "the auto-merge command does not use the head SHA expression"
grep -Fq -- '--merge' "$aggregator" || fail "the auto-merge is not a merge commit"
if grep -Eq -- '--squash|--rebase' "$aggregator"; then
    fail "the auto-merge uses squash or rebase"
fi
needs=$(sed -n 's/^    needs: \[\(.*\)\]$/\1/p' "$aggregator")
case ",$(printf '%s' "$needs" | tr -d ' ')," in
    *",title,"*) ;;
    *) fail "the title job is absent from required.needs" ;;
esac
case ",$(printf '%s' "$needs" | tr -d ' ')," in
    *",release-automerge,"*) fail "the auto-merge job is a required check" ;;
esac
pass ci-automerge-exact-head

# Every job in the aggregator and the release workflow carries a measured bound.
for file in "$aggregator" "$release"; do
    for job in $(list_jobs "$file"); do
        job_block "$file" "$job" | grep -Eq '^    timeout-minutes: [0-9]+$' ||
            fail "the job $job in ${file##*/} has no timeout-minutes"
    done
done
