#!/usr/bin/env bash
# Usage: bash scripts/test_check_pr_test_design.sh
#
# Self-test for scripts/check_pr_test_design.sh. A gate nobody tests passes
# whether or not it still detects anything, so this asserts both directions:
#
#   1. a fully answered body, library change           -> pass
#   2. the untouched template, library change          -> fail
#   3. no Test design section, library change          -> fail
#   4. one answer is a bare "n/a"                      -> fail, naming it
#   5. "n/a — <reason>"                                -> pass
#   6. answers only inside an HTML comment             -> fail (comments ignored)
#   7. the untouched template, no library change       -> pass (exempt)
#   8. CRLF line endings, fully answered               -> pass
#   9. one label missing                               -> fail, naming it
#
# 2 and 6 matter most: they are what the gate would silently stop detecting if
# the label pattern or the comment stripping broke.
set -euo pipefail

readonly repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
readonly checker="${repo_root}/scripts/check_pr_test_design.sh"
readonly template="${repo_root}/.github/pull_request_template.md"

failures=0
fail() { printf 'error: %s\n' "$*" >&2; failures=$((failures + 1)); }

work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT

printf 'include/morph/journal/journal.hpp\ntests/test_action_log.cpp\n' >"$work/lib_files"
printf 'tests/test_action_log.cpp\n.github/workflows/ci.yml\n' >"$work/other_files"

answered() {
    sed -E 's/^(- \*\*[^*]+:\*\*) TODO$/\1 `tests\/test_x.cpp` "covers it"/' "$template"
}

# expect <name> <0|1> <body-file> <files-file> [text that must appear in the output]
expect() {
    local name="$1" want="$2" body="$3" files="$4" needle="${5:-}"
    local got=0 out
    out="$(bash "$checker" "$body" "$files" 2>&1)" || got=$?
    if [[ "$got" -ne "$want" ]]; then
        fail "${name}: exit ${got}, wanted ${want}. Output:"$'\n'"${out}"
    elif [[ -n "$needle" && "$out" != *"$needle"* ]]; then
        fail "${name}: output does not mention '${needle}'. Output:"$'\n'"${out}"
    else
        printf 'ok: %s\n' "$name"
    fi
}

answered >"$work/answered.md"
expect "1 answered" 0 "$work/answered.md" "$work/lib_files"

expect "2 untouched template" 1 "$template" "$work/lib_files" '"Spec rules" is unanswered'

grep -v 'Test design' "$work/answered.md" >"$work/no_section.md"
expect "3 no section" 1 "$work/no_section.md" "$work/lib_files" 'no "## Test design" section'

sed -E 's/^(- \*\*Key scope:\*\*).*/\1 n\/a/' "$work/answered.md" >"$work/bare_na.md"
expect "4 bare n/a" 1 "$work/bare_na.md" "$work/lib_files" '"Key scope" says n/a without saying why'

sed -E 's/^(- \*\*Key scope:\*\*).*/\1 n\/a — the change adds no key/' "$work/answered.md" >"$work/na_reason.md"
expect "5 n/a with reason" 0 "$work/na_reason.md" "$work/lib_files"

{
    printf '## Test design\n\n<!--\n'
    answered | grep -E '^- \*\*'
    printf -- '-->\n'
} >"$work/commented.md"
expect "6 answers inside a comment" 1 "$work/commented.md" "$work/lib_files" '"Spec rules" is missing'

expect "7 exempt" 0 "$template" "$work/other_files" 'nothing to check'

sed 's/$/\r/' "$work/answered.md" >"$work/crlf.md"
expect "8 CRLF" 0 "$work/crlf.md" "$work/lib_files"

grep -v 'Platform:' "$work/answered.md" >"$work/missing_label.md"
expect "9 missing label" 1 "$work/missing_label.md" "$work/lib_files" '"Platform" is missing'

if ((failures > 0)); then
    printf '%d case(s) failed\n' "$failures" >&2
    exit 1
fi
printf 'all cases passed\n'
