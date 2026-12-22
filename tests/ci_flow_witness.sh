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
        injobs && /^  [A-Za-z_][A-Za-z0-9_-]*:$/ {
            name=$0; sub(/^  /, "", name); sub(/:$/, "", name); print name
        }
    ' "$1"
}

# job_block FILE JOB: the job's lines, without the key, up to the next job.
job_block() {
    awk -v job="$2" '
        $0 == "  " job ":" { inblock=1; next }
        inblock && /^  [A-Za-z_][A-Za-z0-9_-]*:$/ { exit }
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
grep -Fq "github.event.pull_request.head.ref == 'release-please--branches--main'" \
    "$aggregator" || fail "the auto-merge does not match the exact release-please ref"
needs=$(sed -n 's/^    needs: \[\(.*\)\]$/\1/p' "$aggregator")
case ",$(printf '%s' "$needs" | tr -d ' ')," in
    *",title,"*) ;;
    *) fail "the title job is absent from required.needs" ;;
esac
case ",$(printf '%s' "$needs" | tr -d ' ')," in
    *",release-automerge,"*) fail "the auto-merge job is a required check" ;;
esac
pass ci-automerge-exact-head

# The release auto-merge produces a Conventional merge subject from the pull
# request title, so release-please can parse the merge that starts the next
# release. It reads the title with `gh pr view` and passes it through
# `--subject`, and it still merges (never squash or rebase).
grep -Fq -- '--subject' "$aggregator" ||
    fail "the auto-merge does not set a merge subject"
grep -Fq 'gh pr view' "$aggregator" ||
    fail "the auto-merge does not read the pull request title"
grep -Fq -- '--json title' "$aggregator" ||
    fail "the auto-merge does not read the title as JSON"
grep -Fq -- '--jq .title' "$aggregator" ||
    fail "the auto-merge does not extract the title"
grep -Fq -- '--subject "$subject"' "$aggregator" ||
    fail "the merge subject is not the pull request title"
if grep -Eq -- '--squash|--rebase' "$aggregator"; then
    fail "the auto-merge uses squash or rebase"
fi
pass ci-automerge-subject

# Every job in the aggregator and the release workflow carries a measured bound.
# A reusable-workflow caller cannot carry timeout-minutes (GitHub rejects it);
# its timeout belongs on the reusable workflow's own jobs, so the called
# workflows are checked directly too.
for file in "$aggregator" "$release" "$workflows/retroarch.yml"; do
    for job in $(list_jobs "$file"); do
        block=$(job_block "$file" "$job")
        printf '%s\n' "$block" | grep -Eq '^    uses:' && continue
        printf '%s\n' "$block" | grep -Eq '^    timeout-minutes: [0-9]+$' ||
            fail "the job $job in ${file##*/} has no timeout-minutes"
    done
done

# ---- tools/check-ci-required.sh planted controls ----

# make_lint_tree NAME: a scratch root with a clean copy of the pull-request
# workflows, so a planted defect is the only difference.
make_lint_tree() {
    tree=$scratch/lint-$1
    rm -rf "$tree"
    mkdir -p "$tree/.github/workflows"
    cp "$aggregator" "$tree/.github/workflows/public-history.yml"
    cp "$workflows/platforms.yml" "$tree/.github/workflows/platforms.yml"
    cp "$workflows/retroarch.yml" "$tree/.github/workflows/retroarch.yml"
    printf '%s' "$tree"
}

# mutate_aggregator TREE MODE: write one planted defect into the aggregator copy.
mutate_aggregator() {
    python3 -I - "$aggregator" "$1/.github/workflows/public-history.yml" "$2" <<'PY'
import sys

src, dst, mode = sys.argv[1], sys.argv[2], sys.argv[3]
t = open(src).read()
if mode == "missing-need":
    needle = "    needs: [private-paths, retroarch, title]\n"
    assert needle in t, needle
    t = t.replace(needle, "    needs: [private-paths, retroarch]\n", 1)
elif mode == "non-success-need":
    needle = '            test "$result" = success\n'
    assert needle in t, needle
    t = t.replace(needle, '            test "$result" = success || :\n', 1)
elif mode == "continue-on-error":
    needle = "        run: |\n          for result in $RESULTS"
    assert needle in t, needle
    t = t.replace(needle, "        continue-on-error: true\n" + needle, 1)
elif mode == "missing-timeout":
    needle = "  title:\n    runs-on: ubuntu-latest\n    timeout-minutes: 5\n"
    assert needle in t, needle
    t = t.replace(needle, "  title:\n    runs-on: ubuntu-latest\n", 1)
elif mode == "path-filter":
    needle = "  pull_request:\n"
    assert needle in t, needle
    t = t.replace(needle, "  pull_request:\n    paths:\n      - docs/**\n", 1)
elif mode == "unmarked-job":
    t = t.rstrip("\n") + (
        "\n\n  extra-job:\n    runs-on: ubuntu-latest\n"
        "    timeout-minutes: 5\n    steps:\n      - run: 'true'\n"
    )
elif mode == "job-id-shape":
    t = t.rstrip("\n") + (
        "\n\n  extra_job:\n    runs-on: ubuntu-latest\n"
        "    timeout-minutes: 5\n    steps:\n      - run: 'true'\n"
    )
else:
    raise SystemExit("unknown mutation: " + mode)
open(dst, "w").write(t)
PY
}

run_lint() {
    lint_status=0
    lint_out=$(sh "$lint" "$1" 2>&1) || lint_status=$?
}

expect_clean() {
    run_lint "$1"
    [ "$lint_status" -eq 0 ] || fail "the lint rejected a clean tree ($2): $lint_out"
}

expect_rule() {
    run_lint "$1"
    [ "$lint_status" -eq 1 ] ||
        fail "the lint status was $lint_status for $2, want 1: $lint_out"
    printf '%s\n' "$lint_out" | grep -qx "ci-rule=$2" ||
        fail "the lint did not report ci-rule=$2: $lint_out"
}

# The real tree passes, and the aggregator lint runs with no ROOT argument too.
expect_clean "$root" "real tree"
pass ci-lint-clean

tree=$(make_lint_tree missing-need)
mutate_aggregator "$tree" missing-need
expect_rule "$tree" missing-need
pass ci-lint-missing-need

tree=$(make_lint_tree non-success)
mutate_aggregator "$tree" non-success-need
expect_rule "$tree" non-success-need
pass ci-lint-non-success-need

tree=$(make_lint_tree continue-on-error)
mutate_aggregator "$tree" continue-on-error
expect_rule "$tree" continue-on-error
pass ci-lint-continue-on-error

tree=$(make_lint_tree missing-timeout)
mutate_aggregator "$tree" missing-timeout
expect_rule "$tree" missing-timeout
pass ci-lint-missing-timeout

tree=$(make_lint_tree path-filter)
mutate_aggregator "$tree" path-filter
expect_rule "$tree" path-filter
pass ci-lint-path-filter

# platforms.yml is exempt by its workflow-level marker: the real copy passes and
# a copy with the marker removed fails the needs rule.
tree=$(make_lint_tree exempt-marker)
grep -v '^# ci-required-exempt: platform-gate-runs-weekly-and-before-release$' \
    "$workflows/platforms.yml" >"$tree/.github/workflows/platforms.yml"
expect_rule "$tree" missing-need
pass ci-lint-exempt-marker

# A new job that joins neither needs nor a marker still fails.
tree=$(make_lint_tree unmarked-job)
mutate_aggregator "$tree" unmarked-job
expect_rule "$tree" missing-need
pass ci-lint-unmarked-job

# A job ID with an underscore is still discovered and must join needs.
tree=$(make_lint_tree job-id-shape)
mutate_aggregator "$tree" job-id-shape
expect_rule "$tree" missing-need
pass ci-lint-job-id-shape

# A *.yaml workflow is discovered, not only *.yml.
tree=$(make_lint_tree yaml-discovery)
cat >"$tree/.github/workflows/extra.yaml" <<'YAML'
name: Extra
on:
  pull_request:
jobs:
  check:
    runs-on: ubuntu-latest
    timeout-minutes: 5
    steps:
      - run: 'true'
YAML
expect_rule "$tree" missing-need
pass ci-lint-yaml-discovery

# A flow-style trigger is discovered as a pull-request workflow.
tree=$(make_lint_tree flow-trigger)
cat >"$tree/.github/workflows/flow.yml" <<'YAML'
name: Flow
on: [push, pull_request]
jobs:
  check:
    runs-on: ubuntu-latest
    timeout-minutes: 5
    steps:
      - run: 'true'
YAML
expect_rule "$tree" missing-need
pass ci-lint-flow-trigger

# pull_request_target is a pull-request workflow too.
tree=$(make_lint_tree pull-request-target)
cat >"$tree/.github/workflows/target.yml" <<'YAML'
name: Target
on:
  pull_request_target:
jobs:
  check:
    runs-on: ubuntu-latest
    timeout-minutes: 5
    steps:
      - run: 'true'
YAML
expect_rule "$tree" missing-need
pass ci-lint-pull-request-target

# A called local reusable workflow is followed: removing its timeout fails.
tree=$(make_lint_tree reusable-timeout)
grep -v '^    timeout-minutes: 20$' "$tree/.github/workflows/retroarch.yml" \
    >"$tree/.github/workflows/retroarch.yml.tmp"
mv "$tree/.github/workflows/retroarch.yml.tmp" \
    "$tree/.github/workflows/retroarch.yml"
expect_rule "$tree" missing-timeout
pass ci-lint-reusable-timeout

