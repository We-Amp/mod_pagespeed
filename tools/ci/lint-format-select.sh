#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Print the C/C++ files the clang-format step must check, one per line.
#
# Run from the repository root. Environment:
#   FORMAT_MODE   full | changed   (from tools/ci/lint-select-scope.sh)
#   FORMAT_LIST   the changed-file list (default .lint-format-files.txt)
#
# full:    every formatted file in the tree.
# changed: the tree files that are named in FORMAT_LIST. A missing list means
#          the scope step broke (it always writes the list), so fail closed.
#          An empty list means no C/C++ file changed: print nothing, exit 0.
#
# The filter reads ALL of the find output. A filter that exits early (grep -f
# with an empty pattern file does) makes find die of SIGPIPE, and under
# pipefail that fails the step although nothing is wrong.
set -euo pipefail

FORMAT_MODE="${FORMAT_MODE:-full}"
FORMAT_LIST="${FORMAT_LIST:-.lint-format-files.txt}"

if [ "${FORMAT_MODE}" = "changed" ]; then
  if [ ! -f "${FORMAT_LIST}" ]; then
    echo "::error::clang-format: FORMAT_MODE=changed but ${FORMAT_LIST} is missing -- the lint scope step did not write it" >&2
    exit 1
  fi
  if [ ! -s "${FORMAT_LIST}" ]; then
    echo "clang-format: no changed C/C++ files to check" >&2
    exit 0
  fi
fi

# Skip generated files: they carry a GENERATED banner and follow the canonical
# source style. net/instaweb/rewriter/generated/ is data2c output, regenerated
# wholesale, never hand-formatted. Files with a "DO NOT EDIT BY HAND" banner
# are dropped as well.
select_all() {
  find pagespeed net -type f \
    \( -name "*.cc" -o -name "*.cpp" -o -name "*.h" -o -name "*.hpp" \) \
    -not -path "pagespeed/iis/*" \
    -not -path "net/instaweb/rewriter/generated/*"
}

# grep -L exits 1 when it lists nothing (every file has the banner).
drop_generated() {
  xargs -r sh -c 'grep -L "DO NOT EDIT BY HAND" "$@" || [ $? -eq 1 ]' sh
}

if [ "${FORMAT_MODE}" = "changed" ]; then
  # awk reads the list, then every line of stdin: no early exit, no SIGPIPE.
  select_all | awk 'NR == FNR { want[$0] = 1; next } ($0 in want)' "${FORMAT_LIST}" - | drop_generated
else
  select_all | drop_generated
fi
