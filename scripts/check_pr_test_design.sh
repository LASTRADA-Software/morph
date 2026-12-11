#!/usr/bin/env bash
# Usage: bash scripts/check_pr_test_design.sh <pr-body-file> <changed-files-file>
#
# Fails a pull request that changes library code (include/morph or src) while
# the "Test design" section of its description is missing or unanswered.
#
# The questions are the ones in AGENTS.md, "Designing the tests for a library
# change". Line coverage cannot see a missing roll-back, catch, check or case,
# so the questions have to be asked explicitly. This gate makes sure they were
# asked. It cannot judge the answers; review does that.
#
# An answer is the test that covers the question, or "n/a — <reason>". Missing
# labels, empty answers, the template's TODO and a bare "n/a" all fail. Text
# inside HTML comments is ignored, so the template's own guidance never counts
# as an answer.
set -euo pipefail

if [[ $# -ne 2 ]]; then
    printf 'usage: %s <pr-body-file> <changed-files-file>\n' "$0" >&2
    exit 2
fi

readonly body_file="$1"
readonly files_file="$2"

readonly labels=(
    "Spec rules"
    "Fails without the fix"
    "Failure halfway"
    "Host code throws"
    "State and operation"
    "Decode into a live object"
    "Key scope"
    "Platform"
    "Limits and closed sets"
)

if ! tr -d '\r' <"$files_file" | grep -Eq '^(include/morph/|src/)'; then
    printf 'check_pr_test_design: no file under include/morph or src changed; nothing to check.\n'
    exit 0
fi

# The body with CRLF normalised and every <!-- ... --> removed, including ones
# that span lines.
body="$(tr -d '\r' <"$body_file" | awk '
    {
        line = $0
        out = ""
        while (length(line) > 0) {
            if (in_comment) {
                end = index(line, "-->")
                if (end == 0) { line = ""; break }
                line = substr(line, end + 3)
                in_comment = 0
            } else {
                start = index(line, "<!--")
                if (start == 0) { out = out line; line = ""; break }
                out = out substr(line, 1, start - 1)
                line = substr(line, start + 4)
                in_comment = 1
            }
        }
        print out
    }')"

problems=()

if ! grep -Eq '^#{2,}[[:space:]]+Test design[[:space:]]*$' <<<"$body"; then
    problems+=('the description has no "## Test design" section (see .github/pull_request_template.md)')
fi

for label in "${labels[@]}"; do
    line="$(grep -E "^[[:space:]]*[-*][[:space:]]+\*\*${label}:\*\*" <<<"$body" | head -n 1 || true)"
    if [[ -z "$line" ]]; then
        problems+=("\"${label}\" is missing")
        continue
    fi
    answer="${line#*\*\*${label}:\*\*}"
    answer="$(sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//' <<<"$answer")"
    lowered="$(tr '[:upper:]' '[:lower:]' <<<"$answer")"
    if [[ -z "$answer" || "$lowered" == "todo" ]]; then
        problems+=("\"${label}\" is unanswered")
    elif [[ "$lowered" =~ ^n/?a([[:space:][:punct:]]|—|–)*$ ]]; then
        problems+=("\"${label}\" says n/a without saying why")
    fi
done

if ((${#problems[@]} > 0)); then
    printf 'error: this PR changes library code, and its Test design section is incomplete:\n' >&2
    for problem in "${problems[@]}"; do
        printf '  - %s\n' "$problem" >&2
    done
    printf 'Answer each question with the test that covers it, or "n/a — <why it cannot arise here>".\n' >&2
    printf 'The questions are explained in AGENTS.md, "Designing the tests for a library change".\n' >&2
    exit 1
fi

printf 'check_pr_test_design: all %d questions answered.\n' "${#labels[@]}"
