#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/lint-select-scope.sh: which clang-tidy and clang-format
# scope the lint job picks for a given event and changed set.
#
# Run: tools/ci/test_lint_select_scope.sh
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SELECT="${HERE}/lint-select-scope.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
CC="${WORK}/cc.txt"
HDR="${WORK}/hdr.txt"
FMT="${WORK}/fmt.txt"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# run_case <name> <event> <diff-rc> <name-status lines (tab separated)> \
#          <want mode line> <want cc> <want hdr> <want fmt>
# <want mode line> is "tidy format nothing", e.g. "scoped changed false".
run_case() {
  local name="$1" event="$2" rc="$3" changed="$4" want_mode="$5" want_cc="$6" want_hdr="$7" want_fmt="$8"
  printf '%s' "${changed}" > "${WORK}/changed.txt"
  local out
  out="$("${SELECT}" "${event}" "${WORK}/changed.txt" "${rc}" "${CC}" "${HDR}" "${FMT}" "${BASE_ARG-abc123}" 2>/dev/null)"
  local got_mode
  got_mode="$(printf '%s\n' "${out}" | sed -n 's/^LINT_MODE=//p;s/^FORMAT_MODE=//p;s/^LINT_NOTHING=//p' | paste -sd' ' -)"
  local got_cc got_hdr got_fmt
  got_cc="$(paste -sd' ' "${CC}")"; got_hdr="$(paste -sd' ' "${HDR}")"; got_fmt="$(paste -sd' ' "${FMT}")"
  if [ "${got_mode}" = "${want_mode}" ] && [ "${got_cc}" = "${want_cc}" ] \
     && [ "${got_hdr}" = "${want_hdr}" ] && [ "${got_fmt}" = "${want_fmt}" ]; then
    pass "${name}"
  else
    fail "${name}: want [${want_mode}|${want_cc}|${want_hdr}|${want_fmt}] got [${got_mode}|${got_cc}|${got_hdr}|${got_fmt}]"
  fi
}

T=$'\t'
PR=pull_request

run_case "one .cc" "${PR}" 0 "M${T}pagespeed/system/system_cache_path.cc"$'\n' \
  "scoped changed false" "pagespeed/system/system_cache_path.cc" "" "pagespeed/system/system_cache_path.cc"

run_case "a header" "${PR}" 0 "M${T}base/x.h"$'\n' \
  "scoped changed false" "" "base/x.h" "base/x.h"

run_case "a .cc and a header" "${PR}" 0 "M${T}base/x.h"$'\n'"A${T}net/y.cc"$'\n' \
  "scoped changed false" "net/y.cc" "base/x.h" "base/x.h net/y.cc"

run_case "merge_group uses the changed set too" "merge_group" 0 "M${T}net/y.cc"$'\n' \
  "scoped changed false" "net/y.cc" "" "net/y.cc"

run_case "docs only: nothing to lint" "${PR}" 0 "M${T}docs/ci/pipelines.md"$'\n'"M${T}README.md"$'\n' \
  "none changed true" "" "" ""

run_case "workflow only: nothing to lint" "${PR}" 0 "M${T}.github/workflows/pipeline-pr.yml"$'\n' \
  "none changed true" "" "" ""

run_case "deleted .cc is not linted or formatted" "${PR}" 0 "D${T}net/old.cc"$'\n' \
  "none changed true" "" "" ""

run_case "IIS .cc is not tidied (not in the Linux compdb)" "${PR}" 0 "M${T}pagespeed/iis/foo.cc"$'\n' \
  "none changed false" "" "" "pagespeed/iis/foo.cc"

run_case "a .cc outside the lint roots is not tidied" "${PR}" 0 "M${T}test/pagespeed/foo_test.cc"$'\n' \
  "none changed false" "" "" "test/pagespeed/foo_test.cc"

run_case ".clang-tidy change lints the whole tree" "${PR}" 0 "M${T}.clang-tidy"$'\n'"M${T}net/y.cc"$'\n' \
  "full changed false" "" "" "net/y.cc"

run_case ".bazelrc change lints the whole tree" "${PR}" 0 "M${T}.bazelrc"$'\n' \
  "full changed false" "" "" ""

run_case "pagespeed.bazelrc change lints the whole tree" "${PR}" 0 "M${T}pagespeed.bazelrc"$'\n' \
  "full changed false" "" "" ""

run_case "the compdb generator lints the whole tree" "${PR}" 0 "M${T}tools/gen_compilation_database.py"$'\n' \
  "full changed false" "" "" ""

run_case "a package BUILD file does not" "${PR}" 0 "M${T}pagespeed/system/BUILD"$'\n' \
  "none changed true" "" "" ""

run_case "the lint scripts lint the whole tree" "${PR}" 0 "M${T}tools/ci/lint-scope-expand.sh"$'\n' \
  "full changed false" "" "" ""

run_case "the selection script lints the whole tree" "${PR}" 0 "M${T}tools/ci/lint-select-scope.sh"$'\n' \
  "full changed false" "" "" ""

run_case ".clang-format change formats the whole tree" "${PR}" 0 "M${T}.clang-format"$'\n' \
  "none full false" "" "" ""

run_case "the format selector formats the whole tree" "${PR}" 0 "M${T}tools/ci/lint-format-select.sh"$'\n' \
  "none full false" "" "" ""

run_case "Dockerfile change formats the whole tree, tidy stays scoped" "${PR}" 0 "M${T}docker/Dockerfile"$'\n' \
  "none full false" "" "" ""

run_case "Dockerfile.lint change formats the whole tree" "${PR}" 0 "M${T}docker/Dockerfile.lint"$'\n' \
  "none full false" "" "" ""

BASE_ARG="" run_case "empty base: whole tree" "${PR}" 0 "" "full full false" "" "" ""
BASE_ARG="" run_case "empty base, merge group: whole tree" "merge_group" 0 "M${T}docs/a.md"$'\n' "full full false" "" "" ""

# Unwritable output paths must fail the script, not print a verdict.
printf 'M\tdocs/a.md\n' > "${WORK}/changed.txt"
for which in 4 5 6; do
  args=("${PR}" "${WORK}/changed.txt" 0 "${CC}" "${HDR}" "${FMT}" abc123)
  args[which - 1]="${WORK}/no-such-dir/out.txt"
  rc=0
  out="$("${SELECT}" "${args[@]}" 2>/dev/null)" || rc=$?
  if [ "${rc}" -ne 0 ] && ! grep -q 'LINT_NOTHING=true' <<< "${out}"; then
    pass "unwritable output ${which} fails closed"
  else
    fail "unwritable output ${which}: rc=${rc} out=[${out}]"
  fi
done

run_case "diff failed: whole tree" "${PR}" 1 "" "full full false" "" "" ""

run_case "empty diff: nothing to lint" "${PR}" 0 "" "none changed true" "" "" ""
rm -f "${WORK}/changed.txt"
out="$("${SELECT}" "${PR}" "${WORK}/changed.txt" 0 "${CC}" "${HDR}" "${FMT}" "${BASE_ARG-abc123}" 2>/dev/null | paste -sd' ' -)"
if [ "${out}" = "LINT_MODE=full FORMAT_MODE=full LINT_NOTHING=false" ]; then pass "missing changed-set file: whole tree"; else fail "missing changed-set file: ${out}"; fi

run_case "dispatch: whole tree" "workflow_dispatch" 0 "" "full full false" "" "" ""
run_case "unknown event: whole tree" "schedule" 0 "" "full full false" "" "" ""
run_case "push: no tidy, whole-tree format" "push" 0 "M${T}net/y.cc"$'\n' "none full false" "" "" ""

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} case(s) failed"
  exit 1
fi
echo "all cases passed"
