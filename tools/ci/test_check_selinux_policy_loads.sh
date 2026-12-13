#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for check_selinux_policy_loads.sh when the policy module recipe
# (install/rpm/selinux/build_policy.sh) is missing: by default the check
# skips with a notice and exits 0; with --require-recipe it fails with an
# error. Hermetic: docker is a shim that fails the test if it is called.
#
# Run: tools/ci/test_check_selinux_policy_loads.sh

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT="${HERE}/check_selinux_policy_loads.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
FAILS=0

mkdir -p "${WORK}/bin" "${WORK}/repo/install/rpm/selinux"
cat > "${WORK}/bin/docker" <<'FAKE'
#!/usr/bin/env bash
echo "docker must not be called: $*" >&2
exit 99
FAKE
chmod +x "${WORK}/bin/docker"
# The module sources are there; only the recipe is missing.
: > "${WORK}/repo/install/rpm/selinux/pagespeed-optimizer.te"
: > "${WORK}/repo/install/rpm/selinux/pagespeed-optimizer.fc"

check() {
  local name="$1" want="$2" got="$3"
  if [ "$want" = "$got" ]; then echo "ok   $name"; else echo "FAIL $name: want '$want' got '$got'"; FAILS=$((FAILS + 1)); fi
}

run() {
  (cd "${WORK}/repo" && PATH="${WORK}/bin:${PATH}" bash "${SCRIPT}" "$@") >"${WORK}/out" 2>&1
}

run
check "no recipe, default: exits 0" 0 "$?"
grep -q '::notice::install/rpm/selinux/build_policy.sh is not on this branch' "${WORK}/out"
check "no recipe, default: notice" 0 "$?"

run --require-recipe
check "no recipe, --require-recipe: exits 1" 1 "$?"
grep -q '::error::install/rpm/selinux/build_policy.sh not found' "${WORK}/out"
check "no recipe, --require-recipe: error" 0 "$?"

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} check(s) failed"
  exit 1
fi
echo "all checks passed"
