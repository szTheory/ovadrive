#!/bin/sh
# Lint the one-required-check invariant of the GitHub Actions workflows.
#
# The `required` job in public-history.yml is the one context branch protection
# requires. Every pull-request job must join its `needs` (or carry an explicit
# exemption marker), the aggregator must use `if: always()` and fail on any
# non-`success` need, `continue-on-error` is banned on the required path, every
# job has a measured timeout, and the aggregator's own `pull_request` trigger
# has no path filter. The lint is offline and typed: it prints a stable
# `ci-rule=<name>` on stderr and exits 1 on the first violation.
#
# It accepts an optional ROOT argument (default `.`) so a witness can lint a
# scratch tree. A workflow-level `# ci-required-exempt: <reason>` marker at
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

# is_pull_request_workflow FILE: true when the workflow triggers on pull_request.
is_pull_request_workflow() {
    grep -Eq '^  pull_request:' "$1"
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
for workflow in "$workflows"/*.yml; do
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

# --- continue-on-error is banned on the required path, except an attestation
# retry step that carries the marker.
check_continue_on_error() {
    block=$(job_block "$1" "$2")
    if printf '%s\n' "$block" | awk '
        prev ~ /ci-attestation-retry/ { prev=$0; next }
        /^[[:space:]]*continue-on-error:[[:space:]]*true[[:space:]]*$/ {
            found=1
        }
        { prev=$0 }
        END { exit found ? 0 : 1 }
    '; then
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

# --- Every job in every pull-request workflow has a measured timeout.
for workflow in "$workflows"/*.yml; do
    if ! is_pull_request_workflow "$workflow"; then
        continue
    fi
    for job in $(list_jobs "$workflow"); do
        block=$(job_block "$workflow" "$job")
        # GitHub rejects timeout-minutes on a job that calls a reusable
        # workflow, so those callers are exempt: their timeout belongs on the
        # reusable workflow's own jobs.
        if printf '%s\n' "$block" | grep -Eq '^    uses:'; then
            continue
        fi
        if ! printf '%s\n' "$block" |
            grep -Eq '^    timeout-minutes:[[:space:]]*[0-9]+[[:space:]]*$'; then
            rule missing-timeout
        fi
    done
done

exit 0
