#!/bin/sh
# Lint the one-required-check invariant of the GitHub Actions workflows.
#
# The `required` job in public-history.yml is the one context branch protection
# requires. Every pull-request job must join its `needs` (or carry an explicit
# exemption marker), the aggregator must use `if: always()` and fail on any
# non-`success` need, `continue-on-error` is banned on the required path, every
# job has a measured timeout, and the aggregator's own `pull_request` trigger
# has no path filter. A job that calls a local reusable workflow is followed, so
# the timeout on the called workflow's own jobs is checked too. The lint is
# offline and typed: it prints a stable `ci-rule=<name>` on stderr and exits 1
# on the first violation.
#
# It accepts an optional ROOT argument (default `.`) so a witness can lint a
# scratch tree. Workflows are discovered as both `*.yml` and `*.yaml`, and
# `pull_request` may be a block (`pull_request:` / `pull_request_target:`) or a
# flow-style list. A workflow-level `# ci-required-exempt: <reason>` marker at
# column 0 exempts a non-aggregator pull-request workflow from the `needs` rule
# only; a job-level marker two spaces above a job key exempts that job. Neither
# marker relaxes the timeout rule, and the path-filter rule is scoped to the
# aggregator's own trigger, so a filtered but exempt workflow still passes.
set -eu

ROOT=${1:-.}
workflows=$ROOT/.github/workflows
aggregator=$workflows/public-history.yml

rule() {
    printf 'ci-rule=%s\n' "$1" >&2
    exit 1
}

[ -f "$aggregator" ] || rule missing-aggregator

# list_jobs FILE: the job names under jobs:, one per line. GitHub job IDs may
# contain letters, digits, underscores and hyphens and start with a letter or
# underscore, so the match is not limited to lowercase names.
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

# has_job_marker FILE JOB: true when the line above the job key is a job-level
# exemption marker.
has_job_marker() {
    awk -v job="$2" '
        $0 == "  " job ":" {
            exit (prev ~ /^  # ci-required-exempt: .+$/) ? 0 : 1
        }
        { prev=$0 }
    ' "$1"
}

# is_pull_request_workflow FILE: true when the workflow triggers on
# pull_request in block or flow form, including pull_request_target.
is_pull_request_workflow() {
    grep -Eq '^  pull_request(_target)?:' "$1" ||
        grep -Eq '^on:[[:space:]]*\[[^]]*pull_request' "$1" ||
        grep -Eq '^on:[[:space:]]*pull_request' "$1"
}

# --- The required job exists, uses if: always() and fails on a non-success need.
grep -qx '  required:' "$aggregator" || rule missing-required
required_block=$(job_block "$aggregator" required)
printf '%s\n' "$required_block" | grep -q '^    if: always()$' ||
    rule non-success-need
printf '%s\n' "$required_block" |
    grep -Eq 'test "\$result" = success[[:space:]]*$' ||
    rule non-success-need

# --- Every aggregator job joins needs unless it carries a job-level marker.
needs_line=$(printf '%s\n' "$required_block" | grep -E '^    needs:' || true)
[ -n "$needs_line" ] || rule missing-need
needs=$(printf '%s\n' "$needs_line" |
    sed -E 's/^    needs:[[:space:]]*\[//; s/\][[:space:]]*$//; s/[[:space:]]//g')
[ -n "$needs" ] || rule missing-need
for job in $(list_jobs "$aggregator"); do
    if [ "$job" = required ]; then
        continue
    fi
    if has_job_marker "$aggregator" "$job"; then
        continue
    fi
    case ",$needs," in
        *",$job,"*) ;;
        *) rule missing-need ;;
    esac
done

# --- A non-aggregator pull-request workflow needs a workflow-level marker: its
# jobs are intentionally not in the aggregator's needs.
for workflow in "$workflows"/*.yml "$workflows"/*.yaml; do
    [ -f "$workflow" ] || continue
    if [ "$workflow" = "$aggregator" ]; then
        continue
    fi
    if ! is_pull_request_workflow "$workflow"; then
        continue
    fi
    if ! grep -Eq '^# ci-required-exempt: .+$' "$workflow"; then
        rule missing-need
    fi
done

# --- continue-on-error is banned on the required path.
check_continue_on_error() {
    block=$(job_block "$1" "$2")
    if printf '%s\n' "$block" |
        grep -Eq '^[[:space:]]*continue-on-error:[[:space:]]*true[[:space:]]*$'; then
        rule continue-on-error
    fi
}
check_continue_on_error "$aggregator" required
for job in $(printf '%s' "$needs" | tr ',' ' '); do
    check_continue_on_error "$aggregator" "$job"
done

# --- The aggregator's own pull_request trigger has no path filter.
trigger=$(awk '
    $0 == "  pull_request:" { inb=1; next }
    inb && /^[^ ]/ { exit }
    inb && /^  [a-zA-Z_]+:/ { exit }
    inb { print }
' "$aggregator")
if printf '%s\n' "$trigger" | grep -Eq '^[[:space:]]+(paths|paths-ignore):'; then
    rule path-filter
fi

# --- Every job in every pull-request workflow has a measured timeout. A job
# that calls a local reusable workflow cannot carry timeout-minutes (GitHub
# rejects it), so the called workflow's own jobs are followed and checked.
timeout_seen=
check_workflow_timeouts() {
    # Reference "$1" directly: recursion gives each frame its own positional
    # parameters, while a named variable would be clobbered by the nested call.
    case " $timeout_seen " in
        *" $1 "*) return 0 ;;
    esac
    timeout_seen="$timeout_seen $1"
    for job in $(list_jobs "$1"); do
        block=$(job_block "$1" "$job")
        if printf '%s\n' "$block" | grep -Eq '^    uses:'; then
            call=$(printf '%s\n' "$block" |
                sed -n 's|^    uses: \./\.github/workflows/\([^[:space:]]*\).*|\1|p' |
                sed -n '1p')
            if [ -n "$call" ]; then
                [ -f "$workflows/$call" ] || rule missing-timeout
                check_workflow_timeouts "$workflows/$call"
            fi
            continue
        fi
        if ! printf '%s\n' "$block" |
            grep -Eq '^    timeout-minutes:[[:space:]]*[0-9]+[[:space:]]*$'; then
            rule missing-timeout
        fi
    done
}

for workflow in "$workflows"/*.yml "$workflows"/*.yaml; do
    [ -f "$workflow" ] || continue
    if ! is_pull_request_workflow "$workflow"; then
        continue
    fi
    check_workflow_timeouts "$workflow"
done

exit 0
