#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/lint-format-select.sh, driven by the real scope script
# tools/ci/lint-select-scope.sh: every event x tidy mode x format mode x
# changed-file count the lint job can reach, run as the clang-format step runs
# it (the selector piped into a consumer, under pipefail).
#
# Run: tools/ci/test_lint_format_select.sh
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCOPE="${HERE}/lint-select-scope.sh"
SELECT="${HERE}/lint-format-select.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
TREE="${WORK}/tree"
CC="${WORK}/cc.txt"; HDR="${WORK}/hdr.txt"; FMT="${TREE}/.lint-format-files.txt"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# A small tree: files the step formats, files it excludes, files outside its
# directories, and a large directory so the find output overflows a pipe buffer
# (an early-exiting filter must not be able to hide behind a short stream).
mkdir -p "${TREE}"/{base,pagespeed/system,pagespeed/iis,pagespeed/big,pagespeed/envoy,net/instaweb/rewriter/generated,net/y,test/pagespeed,tools/ci,docs}
for f in net/y/y.h pagespeed/system/a.cc pagespeed/system/b.cc net/y/y.cc \
         pagespeed/iis/foo.cc pagespeed/envoy/e.cc net/instaweb/rewriter/generated/g.cc \
         pagespeed/system/gen.cc test/pagespeed/foo_test.cc tools/ci/outside.cc docs/a.md; do
  : > "${TREE}/${f}"
done
echo '// DO NOT EDIT BY HAND' > "${TREE}/pagespeed/system/gen.cc"
i=0
while [ "${i}" -lt 3000 ]; do : > "${TREE}/pagespeed/big/a_long_file_name_to_fill_the_pipe_${i}.cc"; i=$((i + 1)); done

T=$'\t'
# select <mode>: run the selector as the workflow step does, in the tree.
# Sets GOT (selected files, sorted and space-joined, big dir elided), SEL_RC, SEL_ERR.
SEL_RC=0; SEL_ERR=""; GOT=""
select_files() {
  local mode="$1" out
  SEL_RC=0
  out="$(cd "${TREE}" && set -o pipefail && FORMAT_MODE="${mode}" bash "${SELECT}" 2>"${WORK}/err.txt" | cat)" || SEL_RC=$?
  SEL_ERR="$(cat "${WORK}/err.txt")"
  GOT="$(printf '%s\n' "${out}" | grep -v 'pagespeed/big/' | sort | paste -sd' ' -)"
}

# case <name> <event> <changed lines> <want tidy> <want format> <want LINT_NOTHING> <want files>
# LINT_NOTHING gates the whole job (if: env.LINT_NOTHING != 'true'); the failing
# cell is "0 files, LINT_NOTHING=false".
run_case() {
  local name="$1" event="$2" changed="$3" want_tidy="$4" want_fmt="$5" want_nothing="$6" want_files="$7"
  printf '%s' "${changed}" > "${WORK}/changed.txt"
  local out tidy fmt nothing got
  out="$("${SCOPE}" "${event}" "${WORK}/changed.txt" 0 "${CC}" "${HDR}" "${FMT}" abc123 2>/dev/null)"
  tidy="$(sed -n 's/^LINT_MODE=//p' <<< "${out}")"
  fmt="$(sed -n 's/^FORMAT_MODE=//p' <<< "${out}")"
  nothing="$(sed -n 's/^LINT_NOTHING=//p' <<< "${out}")"
  select_files "${fmt}"; got="${GOT}"
  # full mode lists the whole tree: compare only the non-big part.
  if [ "${tidy}" = "${want_tidy}" ] && [ "${fmt}" = "${want_fmt}" ] && [ "${nothing}" = "${want_nothing}" ] && [ "${SEL_RC}" -eq 0 ] && [ "${got}" = "${want_files}" ]; then
    pass "${name} [${event}]"
  else
    fail "${name} [${event}]: want tidy=${want_tidy} format=${want_fmt} nothing=${want_nothing} files=[${want_files}] rc=0; got tidy=${tidy} format=${fmt} nothing=${nothing} files=[${got}] rc=${SEL_RC}"
  fi
}

WHOLE="net/y/y.cc net/y/y.h pagespeed/envoy/e.cc pagespeed/system/a.cc pagespeed/system/b.cc"

for EV in pull_request merge_group; do
  # tidy=none, format=changed, 0 files
  run_case "docs only" "${EV}" "M${T}docs/a.md"$'\n' none changed true ""
  run_case "deleted-only .cc" "${EV}" "D${T}net/old.cc"$'\n' none changed true ""
  run_case "base/ is outside the format dirs" "${EV}" "M${T}base/x.h"$'\n' scoped changed false ""
  run_case "file outside the format dirs" "${EV}" "M${T}tools/ci/outside.cc"$'\n' none changed false ""
  run_case "test tree .cc is outside the format dirs" "${EV}" "M${T}test/pagespeed/foo_test.cc"$'\n' none changed false ""
  run_case "excluded IIS .cc" "${EV}" "M${T}pagespeed/iis/foo.cc"$'\n' none changed false ""
  run_case "excluded generated directory" "${EV}" "M${T}net/instaweb/rewriter/generated/g.cc"$'\n' scoped changed false ""
  run_case "DO NOT EDIT BY HAND banner" "${EV}" "M${T}pagespeed/system/gen.cc"$'\n' scoped changed false ""
  # tidy=full, format=changed, 0 files (the failing cell)
  run_case ".clang-tidy only" "${EV}" "M${T}.clang-tidy"$'\n' full changed false ""
  run_case "bazelrc + MODULE + sbom + changelog + yaml" "${EV}" \
    "M${T}.bazelrc"$'\n'"M${T}MODULE.bazel"$'\n'"M${T}sbom/a.json"$'\n'"M${T}changelog.d/x.md"$'\n'"M${T}.github/workflows/y.yml"$'\n' full changed false ""
  run_case "compdb generator only" "${EV}" "M${T}tools/gen_compilation_database.py"$'\n' full changed false ""
  # tidy=full, format=changed, 1 and many files
  run_case ".clang-tidy + one .cc" "${EV}" "M${T}.clang-tidy"$'\n'"M${T}pagespeed/system/a.cc"$'\n' full changed false "pagespeed/system/a.cc"
  run_case "pagespeed.bazelrc + many files" "${EV}" \
    "M${T}pagespeed.bazelrc"$'\n'"M${T}pagespeed/system/a.cc"$'\n'"M${T}net/y/y.h"$'\n'"A${T}net/y/y.cc"$'\n' \
    full changed false "net/y/y.cc net/y/y.h pagespeed/system/a.cc"
  # tidy=scoped, format=changed, 1 and many files; header-only; rename
  run_case "one .cc" "${EV}" "M${T}pagespeed/system/a.cc"$'\n' scoped changed false "pagespeed/system/a.cc"
  run_case "header only" "${EV}" "M${T}net/y/y.h"$'\n' scoped changed false "net/y/y.h"
  run_case "many files" "${EV}" "M${T}pagespeed/system/a.cc"$'\n'"M${T}pagespeed/system/b.cc"$'\n'"M${T}net/y/y.h"$'\n' \
    scoped changed false "net/y/y.h pagespeed/system/a.cc pagespeed/system/b.cc"
  run_case "rename (delete old + add new)" "${EV}" "D${T}pagespeed/system/old.cc"$'\n'"A${T}pagespeed/system/a.cc"$'\n' scoped changed false "pagespeed/system/a.cc"
  run_case "changed .cc plus an excluded one" "${EV}" "M${T}pagespeed/system/a.cc"$'\n'"M${T}pagespeed/iis/foo.cc"$'\n' scoped changed false "pagespeed/system/a.cc"
  run_case "changed file not in the tree (deleted later)" "${EV}" "M${T}pagespeed/system/gone.cc"$'\n' scoped changed false ""
  # format=full
  run_case ".clang-format change" "${EV}" "M${T}.clang-format"$'\n' none full false "${WHOLE}"
  run_case "Dockerfile change" "${EV}" "M${T}docker/Dockerfile"$'\n' none full false "${WHOLE}"
done

# push and dispatch: tidy and format ignore the changed set; format is whole tree.
run_case "push" push "M${T}.bazelrc"$'\n' none full false "${WHOLE}"
run_case "push, no changes" push "" none full false "${WHOLE}"
run_case "dispatch" workflow_dispatch "" full full false "${WHOLE}"

# Selector contract, driven directly.
# An empty list: success, a clear line, nothing selected, even with a stream
# far larger than a pipe buffer (the broken-pipe case).
: > "${FMT}"
select_files changed; got="${GOT}"
if [ "${SEL_RC}" -eq 0 ] && [ -z "${got}" ] && grep -q 'no changed C/C++ files to check' <<< "${SEL_ERR}"; then
  pass "empty list: exit 0, message, nothing selected"
else
  fail "empty list: rc=${SEL_RC} out=[${got}] err=[${SEL_ERR}]"
fi
# The workflow pipeline shape: selector into xargs -r under pipefail.
rc=0; (cd "${TREE}" && set -o pipefail && FORMAT_MODE=changed bash "${SELECT}" 2>/dev/null | xargs -r echo >/dev/null) || rc=$?
if [ "${rc}" -eq 0 ]; then pass "empty list: step pipeline succeeds under pipefail"; else fail "empty list: step pipeline rc=${rc}"; fi

# A missing list under changed fails closed.
rm -f "${FMT}"
select_files changed; got="${GOT}"
if [ "${SEL_RC}" -ne 0 ] && [ -z "${got}" ] && grep -q '::error::' <<< "${SEL_ERR}"; then
  pass "missing list: fails closed with ::error::"
else
  fail "missing list: rc=${SEL_RC} out=[${got}] err=[${SEL_ERR}]"
fi
# ... but a missing list is irrelevant to full mode.
select_files full; got="${GOT}"
if [ "${SEL_RC}" -eq 0 ] && [ "${got}" = "${WHOLE}" ]; then pass "full mode ignores the list"; else fail "full mode: rc=${SEL_RC} out=[${got}]"; fi

# A list entry that matches only partially is not selected (exact lines).
printf 'a.cc\npagespeed/system\npagespeed/system/a.cc.bak\n' > "${FMT}"
select_files changed; got="${GOT}"
if [ "${SEL_RC}" -eq 0 ] && [ -z "${got}" ]; then pass "partial path matches select nothing"; else fail "partial match: rc=${SEL_RC} out=[${got}]"; fi

# The list is consumed in full: a large selection comes through intact.
printf 'pagespeed/big/a_long_file_name_to_fill_the_pipe_2999.cc\npagespeed/system/a.cc\n' > "${FMT}"
n="$(cd "${TREE}" && FORMAT_MODE=changed bash "${SELECT}" 2>/dev/null | wc -l | tr -d ' ')"
if [ "${n}" = "2" ]; then pass "list with a file from the big directory"; else fail "big directory: ${n} files"; fi

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} case(s) failed"
  exit 1
fi
echo "all cases passed"
