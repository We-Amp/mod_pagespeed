#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/full_request_check.sh: a fake `gh` on PATH that serves
# JSON fixtures written by each case, and a temporary git repository with
# squash-style commits.
#
# Run: tools/ci/test_full_request_check.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${HERE}/full_request_check.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

BIN="${WORK}/bin"
API="${WORK}/api"
mkdir -p "${BIN}"
# Fake gh: `gh api <endpoint>` prints ${API}/<key>.json, where <key> is the
# endpoint path without the query string and with / replaced by _. A file
# <key>.fail makes the call fail; <key>.failonce fails the first call only.
# The query string of every call is logged, so a case can assert it.
cat > "${BIN}/gh" <<'GH'
#!/usr/bin/env bash
[ "$1" = "api" ] || { echo "unexpected gh $*" >&2; exit 2; }
echo "$2" >> "${FAKE_LOG}"
path="${2%%\?*}"
key="$(printf '%s' "${path}" | tr '/' '_')"
if [ -f "${FAKE_API}/${key}.fail" ]; then echo "HTTP 502" >&2; exit 1; fi
if [ -f "${FAKE_API}/${key}.failonce" ]; then rm -f "${FAKE_API}/${key}.failonce"; echo "HTTP 502" >&2; exit 1; fi
[ -f "${FAKE_API}/${key}.json" ] || { echo "HTTP 404 ${path}" >&2; exit 1; }
cat "${FAKE_API}/${key}.json"
GH
chmod +x "${BIN}/gh"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

REPO="${WORK}/repo"
R="We-Amp/example"
SHA_A="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
SHA_B="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"
SHA_OLD="cccccccccccccccccccccccccccccccccccccccc"

# make_repo <subject>... -> a base commit (origin/main) plus one commit each.
make_repo() {
  rm -rf "${REPO}"
  git init -q "${REPO}"
  git -C "${REPO}" config user.email t@example.invalid
  git -C "${REPO}" config user.name t
  git -C "${REPO}" commit -q --allow-empty -m "base (#1)"
  git -C "${REPO}" update-ref refs/remotes/origin/main "$(git -C "${REPO}" rev-parse HEAD)"
  local s
  for s in "$@"; do
    git -C "${REPO}" commit -q --allow-empty -m "${s}"
  done
  HEAD_SHA="$(git -C "${REPO}" rev-parse HEAD)"
}

reset_api() { rm -rf "${API}"; mkdir -p "${API}"; : > "${WORK}/gh.log"; }

# pr <n> <head sha> <labels, comma separated>
pr() {
  local labels="" l
  IFS=',' read -r -a ls <<<"$3"
  for l in ${ls[@]+"${ls[@]}"}; do
    labels="${labels:+${labels},}{\"name\":\"${l}\"}"
  done
  printf '{"number":%s,"head":{"sha":"%s"},"labels":[%s]}\n' "$1" "$2" "${labels}" \
    > "${API}/repos_${R%%/*}_${R#*/}_pulls_$1.json"
}

# runs <head sha> <id:status:conclusion[:sha]>...  (conclusion "-" is null)
runs() {
  local sha="$1" body="" e id st co hs
  shift
  for e in "$@"; do
    IFS=':' read -r id st co hs <<<"${e}"
    [ "${co}" = "-" ] && co=null || co="\"${co}\""
    body="${body:+${body},}{\"id\":${id},\"name\":\"Full tier result\",\"head_sha\":\"${hs:-${sha}}\",\"status\":\"${st}\",\"conclusion\":${co}}"
  done
  printf '{"total_count":%s,"check_runs":[%s]}\n' "$#" "${body}" \
    > "${API}/repos_${R%%/*}_${R#*/}_commits_${sha}_check-runs.json"
}

run_check() {
  (cd "${REPO}" && PATH="${BIN}:${PATH}" FAKE_API="${API}" FAKE_LOG="${WORK}/gh.log" \
    FRC_RETRY_DELAY=0 DEFAULT_BRANCH=main HEAD_SHA="${HEAD_SHA}" GITHUB_REPOSITORY="${R}" \
    GITHUB_STEP_SUMMARY="${WORK}/summary.md" bash "${CHECK}" > "${WORK}/out.txt" 2>&1)
}

expect_pass() { # <name>
  if run_check; then pass "$1"; else fail "$1: refused: $(cat "${WORK}/out.txt")"; fi
}

expect_fail() { # <name> <message substring>
  if run_check; then
    fail "$1: passed unexpectedly: $(cat "${WORK}/out.txt")"
  elif ! grep -qF -- "$2" "${WORK}/out.txt"; then
    fail "$1: failed without '$2': $(cat "${WORK}/out.txt")"
  else
    pass "$1"
  fi
}

make_repo "feat: one (#11)"

# 1. No label: nothing to check, no check-runs call.
reset_api; pr 11 "${SHA_A}" "documentation"
expect_pass "no label"
if grep -q check-runs "${WORK}/gh.log"; then fail "no label: check runs were listed"; else pass "no label: no check-runs call"; fi

# 2. Label and a green check on the current head.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:success"
expect_pass "label, green on head"
if grep -qF "commits/${SHA_A}/check-runs?check_name=Full%20tier%20result&filter=all&app_id=15368&per_page=100" "${WORK}/gh.log"; then
  pass "query pins the name, all suites and the Actions app"
else
  fail "query: $(cat "${WORK}/gh.log")"
fi

# 3. Label and a red check on the current head.
reset_api; pr 11 "${SHA_A}" "documentation,ci:full-once"; runs "${SHA_A}" "500:completed:failure"
expect_fail "label, red on head" "completed/failure"

# 4. Label; green only on an old head: the current head has no check run.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_OLD}" "400:completed:success"; runs "${SHA_A}"
expect_fail "label, green on an old sha only" "no 'Full tier result' check on its head ${SHA_A}"

# 5. Stale red, newer green (two suites: the label was removed and re-added).
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "501:completed:success" "300:completed:failure"
expect_pass "stale red, newer green"

# 6. Stale green, newer red.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "300:completed:success" "501:completed:failure"
expect_fail "stale green, newer red" "completed/failure"

# 7. Stale green, newer one still running (null conclusion).
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "300:completed:success" "501:in_progress:-"
expect_fail "stale green, newer running" "in_progress/none"

# 8. Completed with an empty conclusion.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:"
expect_fail "completed, empty conclusion" "completed/none"

# 9. Cancelled (a third request replaced a pending one).
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:cancelled"
expect_fail "cancelled" "completed/cancelled"

# 10. Missing check: the listing has no run at all.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}"
expect_fail "missing check" "no 'Full tier result' check"

# 11. A check run for another sha in the response is not counted.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:success:${SHA_OLD}"
expect_fail "check run of another sha ignored" "no 'Full tier result' check"

# 12. API errors fail closed: the pull request, then the check runs.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:success"
: > "${API}/repos_We-Amp_example_pulls_11.fail"
expect_fail "API error on the pull request" "could not read PR #11 after 3 tries"
if [ "$(grep -c 'pulls/11' "${WORK}/gh.log")" = 3 ]; then pass "three tries"; else fail "tries: $(cat "${WORK}/gh.log")"; fi
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:success"
: > "${API}/repos_We-Amp_example_commits_${SHA_A}_check-runs.fail"
expect_fail "API error on the check runs" "could not list the check runs of PR #11"

# 13. A transient error is retried.
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:success"
: > "${API}/repos_We-Amp_example_commits_${SHA_A}_check-runs.failonce"
expect_pass "one transient error, then green"

# 14. Unparseable responses fail closed.
reset_api; echo 'not json' > "${API}/repos_We-Amp_example_pulls_11.json"
expect_fail "unparseable pull request" "could not parse PR #11"
reset_api; pr 11 "${SHA_A}" "ci:full-once"
echo '{"message":"x"}' > "${API}/repos_We-Amp_example_commits_${SHA_A}_check-runs.json"
expect_fail "unparseable check runs" "could not parse the check runs of PR #11"
reset_api; echo '{"number":11,"labels":[{"name":"ci:full-once"}]}' > "${API}/repos_We-Amp_example_pulls_11.json"
expect_fail "pull request without a head sha" "no readable head sha"

# 15. More check runs than the page holds: undecidable, fail.
reset_api; pr 11 "${SHA_A}" "ci:full-once"
printf '{"total_count":101,"check_runs":[{"id":1,"name":"Full tier result","head_sha":"%s","status":"completed","conclusion":"success"}]}\n' "${SHA_A}" \
  > "${API}/repos_We-Amp_example_commits_${SHA_A}_check-runs.json"
expect_fail "truncated listing" "than one page holds"

# 16. A stacked group: every pull request is checked.
make_repo "feat: one (#11)" "fix: two (#12)"
reset_api; pr 11 "${SHA_A}" ""; pr 12 "${SHA_B}" "ci:full-once"; runs "${SHA_B}" "500:completed:success"
expect_pass "group of two, labelled one green"
reset_api; pr 11 "${SHA_A}" "ci:full-once"; runs "${SHA_A}" "500:completed:failure"
pr 12 "${SHA_B}" "ci:full-once"; runs "${SHA_B}" "500:completed:success"
expect_fail "group of two, the entry ahead is red" "PR #11: ci:full-once, the newest"

# 17. Group shape refusals.
make_repo "feat: no number"
reset_api
expect_fail "commit without a PR number" "has no PR number"
make_repo
reset_api
expect_fail "empty group" "empty merge group"
make_repo "feat: one (#11)" "feat: again (#11)"
reset_api
expect_fail "one PR, two commits" "maps to more than one commit"

# 18. Missing environment fails closed.
make_repo "feat: one (#11)"
reset_api; pr 11 "${SHA_A}" ""
if (cd "${REPO}" && PATH="${BIN}:${PATH}" FAKE_API="${API}" FAKE_LOG="${WORK}/gh.log" \
    HEAD_SHA="${HEAD_SHA}" GITHUB_REPOSITORY="${R}" bash "${CHECK}" >/dev/null 2>&1); then
  fail "no DEFAULT_BRANCH: passed"
else
  pass "no DEFAULT_BRANCH: refused"
fi

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} case(s) failed"
  exit 1
fi
echo "all full_request_check cases passed"
