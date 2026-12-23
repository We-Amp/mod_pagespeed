#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for tools/ci/upgrade_rehearsal_version.py, and for the tag the rehearsal
# script downloads. Run: tools/ci/test_upgrade_rehearsal_version.sh
set -uo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
FAILS=0
rel() { printf '{"tagName":"%s","isDraft":%s,"isPrerelease":%s}' "$1" "${2:-false}" "${3:-false}"; }
LIST="[$(rel nginxorg-v2.13.0-ngx1.30.9),$(rel module-v2.9.2),$(rel module-v2.13.0),$(rel module-v2.12.0),$(rel module-v2.14.0-rc.1 false true),$(rel module-v2.15.0 true)]"
t() { # <pin> <expected output, or ERROR> <releases>
  local out rc=0 want_rc=0 want="$2"
  [ "$want" = ERROR ] && { want=""; want_rc=1; }
  out="$(RELEASES="$3" python3 -I "$HERE/upgrade_rehearsal_version.py" "$1" 2>/dev/null)" || rc=$?
  if [ "$out" = "$want" ] && [ "$rc" = "$want_rc" ]; then echo "PASS: $1 -> $2"
  else echo "FAIL: $1: got '$out' exit $rc, want $2"; FAILS=$((FAILS + 1)); fi
}
t 2.13.0 2.13.0 "$LIST"        # released
t 2.12.0 2.12.0 "$LIST"        # released, not the newest
t 2.14.0-rc.1 2.14.0-rc.1 "$LIST"
t 2.14.0 2.13.0 "$LIST"        # being cut: only a pre-release exists
t 2.15.0 2.13.0 "$LIST"        # being cut: only a draft exists
t 2.10.0 ERROR "$LIST"         # older, 2.10 > 2.9 numerically, and missing
t 2.11.1 ERROR "$LIST"
t v2.13.0 ERROR "$LIST"
t 2.13.0 ERROR '[]'
t 2.13.0 ERROR "[$(rel v2.13.0)]"   # the old tag name is not a module release
t 2.13.0 ERROR ''
grep -qx 'RELEASE_TAG="module-v${RC}"' "$HERE/../../install/upgrade_test/run_upgrade_test.sh" \
  || { echo "FAIL: run_upgrade_test.sh does not download module-v<version>"; FAILS=$((FAILS + 1)); }
[ "$FAILS" = 0 ] || { echo "$FAILS case(s) failed"; exit 1; }
echo "all cases passed"
