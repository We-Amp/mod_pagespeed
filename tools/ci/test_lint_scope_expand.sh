#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/lint-scope-expand.sh against a small synthetic source tree
# (base/, pagespeed/, net/) in a temporary directory.
#
# Run: tools/ci/test_lint_scope_expand.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXPAND="${HERE}/lint-scope-expand.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

mkdir -p "${WORK}/pagespeed/a" "${WORK}/base" "${WORK}/net" "${WORK}/pagespeed/iis"
cd "${WORK}"
# leaf.h <- one.cc, two.cc ; mid.h includes leaf.h <- three.cc ;
# top.h includes mid.h <- four.cc (transitive, two hops from leaf.h);
# orphan.h is included by nobody; deep.h is included only by deep_wrap.h,
# which deep_user.cc includes; the IIS TU is carved out by its root.
: > pagespeed/a/leaf.h
printf '#include "pagespeed/a/leaf.h"\n' > pagespeed/a/mid.h
printf '#include "pagespeed/a/mid.h"\n' > pagespeed/a/top.h
: > pagespeed/a/orphan.h
printf '#include "pagespeed/a/leaf.h"\n#include <gtest/gtest.h>\n' > pagespeed/a/one.cc
printf '#include "pagespeed/a/leaf.h"\n' > base/two.cc
printf '#include "pagespeed/a/mid.h"\n' > base/three.cc
printf '#include "pagespeed/a/top.h"\n' > net/four.cc
printf '#include "pagespeed/a/leaf.h"\n' > pagespeed/iis/iis_user.cc
# A same-named header elsewhere must not be confused with pagespeed/a/leaf.h.
mkdir -p pagespeed/b
: > pagespeed/b/leaf.h
printf '#include "pagespeed/b/leaf.h"\n' > base/six.cc
: > pagespeed/a/pair.h
printf '#include "pagespeed/a/pair.h"\n' > base/seven.cc
printf '#include "pagespeed/a/pair.h"\n' > base/eight.cc
: > pagespeed/a/deep.h
printf '#include "pagespeed/a/deep.h"\n' > pagespeed/a/deep_wrap.h
printf '#include "pagespeed/a/deep_wrap.h"\n' > base/deep_user.cc
# shadow.h is included directly only by an IIS TU (carved out); the .cc that
# matters reaches it through shadow_wrap.h.
: > pagespeed/a/shadow.h
printf '#include "pagespeed/a/shadow.h"\n' > pagespeed/iis/shadow_iis.cc
printf '#include "pagespeed/a/shadow.h"\n' > pagespeed/a/shadow_wrap.h
printf '#include "pagespeed/a/shadow_wrap.h"\n' > base/shadow_user.cc

# An include cycle (cyc_a.h <-> cyc_b.h) must terminate.
printf '#include "pagespeed/a/cyc_b.h"\n' > pagespeed/a/cyc_a.h
printf '#include "pagespeed/a/cyc_a.h"\n' > pagespeed/a/cyc_b.h
printf '#include "pagespeed/a/cyc_a.h"\n' > base/cyc_user.cc

CC="${WORK}/cc.txt"
HDR="${WORK}/hdr.txt"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# run_case <name> <cc lines> <header lines> <expected output (newline separated)>
run_case() {
  local name="$1" cc="$2" hdr="$3" want="$4"
  printf '%s' "${cc}" > "${CC}"
  printf '%s' "${hdr}" > "${HDR}"
  local got rc=0
  got="$("${EXPAND}" "${CC}" "${HDR}")" || rc=$?
  if [ "${rc}" -ne 0 ]; then fail "${name}: exit ${rc}"; return; fi
  if [ "${got}" = "${want}" ]; then pass "${name}"; else
    fail "${name}: want [${want}] got [${got}]"
  fi
  if grep -q '^[[:space:]]*$' <<< "${got}" && [ -n "${got}" ]; then
    fail "${name}: blank line emitted"
  fi
}

run_case "changed .cc only" $'base/two.cc\n' "" "base/two.cc"

run_case "leaf header with two includers" "" $'pagespeed/a/pair.h\n' $'base/eight.cc\nbase/seven.cc'

run_case "same-named header elsewhere is not confused" "" $'pagespeed/b/leaf.h\n' "base/six.cc"

# iis_user.cc includes leaf.h too; the root carve-out drops it. four.cc reaches
# leaf.h only through top.h and mid.h, so a header change does not lint it
# (direct includers only).
run_case "leaf header: direct includers only" "" $'pagespeed/a/leaf.h\n' $'base/two.cc\npagespeed/a/one.cc'

run_case "top header: its direct includer" "" $'pagespeed/a/top.h\n' "net/four.cc"

run_case "mid header: direct includer, not the includer above top.h" "" $'pagespeed/a/mid.h\n' "base/three.cc"

run_case "header reached only through another header falls back to transitive" "" \
  $'pagespeed/a/deep.h\n' "base/deep_user.cc"

run_case "header whose direct includers are all carved out falls back to transitive" "" \
  $'pagespeed/a/shadow.h\n' "base/shadow_user.cc"

run_case "header with no includers" "" $'pagespeed/a/orphan.h\n' ""

run_case "changed .cc plus header are merged" $'base/six.cc\n' $'pagespeed/a/mid.h\n' \
  $'base/six.cc\nbase/three.cc'

run_case "include cycle terminates" "" $'pagespeed/a/cyc_a.h\n' "base/cyc_user.cc"

run_case "include cycle terminates in the transitive fallback" "" $'pagespeed/a/cyc_b.h\n' "base/cyc_user.cc"

run_case "changed .cc under the IIS root is carved out" $'pagespeed/iis/iis_user.cc\n' "" ""

run_case "empty inputs" "" "" ""

run_case "blank lines in the input lists" $'\n\nbase/two.cc\n\n' $'\n\n' "base/two.cc"

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} case(s) failed"
  exit 1
fi
echo "all cases passed"
