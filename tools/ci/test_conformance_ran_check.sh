#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for tools/ci/conformance_ran_check.sh: the whole truth table of the
# four job results for each port, with APACHE_SPLIT false and true.
#
# Run: tools/ci/test_conformance_ran_check.sh

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${HERE}/conformance_ran_check.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

RESULTS="success failure cancelled skipped"
# The (system tests, conformance) pairs that pass, written out rather than
# derived, so the test does not restate the script's rule.
OK_PAIRS=" success/success skipped/skipped failure/success failure/failure failure/cancelled cancelled/success cancelled/failure cancelled/cancelled "

want_pair() { # <S> <C> -> 0 or 1
  case "${OK_PAIRS}" in *" $1/$2 "*) echo 0 ;; *) echo 1 ;; esac
}

run() { # <expected rc> <description> VAR=value...
  local want="$1" what="$2" rc=0
  shift 2
  env -u NGINX_SYS_RESULT -u NGINX_CONF_RESULT -u APACHE_SYS_RESULT -u APACHE_CONF_RESULT \
    -u APACHE_SPLIT \
    FULL_TIER=true NGINX_CONF_TESTED=true APACHE_CONF_TESTED=true "$@" bash "${CHECK}" > "${WORK}/out" 2>&1 || rc=$?
  if [ "${rc}" -eq "${want}" ]; then pass "${what} -> exit ${want}"
  else fail "${what}: exit ${rc}, want ${want}: $(cat "${WORK}/out")"; fi
}

# nginx alone (APACHE_SPLIT=false): every pair; the Apache results are not
# read, so an absent or contradictory Apache pair changes nothing.
for s in ${RESULTS}; do
  for c in ${RESULTS}; do
    w="$(want_pair "${s}" "${c}")"
    run "${w}" "split=false nginx ${s}/${c}" APACHE_SPLIT=false \
      NGINX_SYS_RESULT="${s}" NGINX_CONF_RESULT="${c}"
    run "${w}" "split=false nginx ${s}/${c}, Apache success/skipped" APACHE_SPLIT=false \
      NGINX_SYS_RESULT="${s}" NGINX_CONF_RESULT="${c}" \
      APACHE_SYS_RESULT=success APACHE_CONF_RESULT=skipped
  done
done

# Both ports (APACHE_SPLIT=true): every Apache pair beside a good and a bad
# nginx pair, and every nginx pair beside a good Apache pair.
for s in ${RESULTS}; do
  for c in ${RESULTS}; do
    w="$(want_pair "${s}" "${c}")"
    run "${w}" "split=true Apache ${s}/${c}, nginx success/success" APACHE_SPLIT=true \
      APACHE_SYS_RESULT="${s}" APACHE_CONF_RESULT="${c}" \
      NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
    run 1 "split=true Apache ${s}/${c}, nginx success/skipped" APACHE_SPLIT=true \
      APACHE_SYS_RESULT="${s}" APACHE_CONF_RESULT="${c}" \
      NGINX_SYS_RESULT=success NGINX_CONF_RESULT=skipped
    run "${w}" "split=true nginx ${s}/${c}, Apache skipped/skipped" APACHE_SPLIT=true \
      NGINX_SYS_RESULT="${s}" NGINX_CONF_RESULT="${c}" \
      APACHE_SYS_RESULT=skipped APACHE_CONF_RESULT=skipped
  done
done

# An absent, empty or unknown result fails.
run 1 "split=true, Apache conformance result absent" APACHE_SPLIT=true \
  APACHE_SYS_RESULT=success NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
run 1 "split=true, Apache conformance result empty, system tests skipped" APACHE_SPLIT=true \
  APACHE_SYS_RESULT=skipped APACHE_CONF_RESULT= NGINX_SYS_RESULT=skipped NGINX_CONF_RESULT=skipped
run 1 "split=true, Apache system-test result absent" APACHE_SPLIT=true \
  APACHE_CONF_RESULT=success NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
run 1 "nginx conformance result absent" APACHE_SPLIT=false NGINX_SYS_RESULT=success
run 1 "nginx system-test result absent" APACHE_SPLIT=false NGINX_CONF_RESULT=skipped
run 1 "nginx results both absent" APACHE_SPLIT=false
run 1 "nginx conformance result unknown" APACHE_SPLIT=false \
  NGINX_SYS_RESULT=success NGINX_CONF_RESULT=neutral
run 1 "nginx system-test result in upper case" APACHE_SPLIT=false \
  NGINX_SYS_RESULT=Success NGINX_CONF_RESULT=success
# A conformance job that passed without running a row: NOT TESTED, which only
# the full tier refuses. An absent output counts as not tested.
OK="APACHE_SPLIT=true NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success APACHE_SYS_RESULT=success APACHE_CONF_RESULT=success"
for t in false ''; do
  # shellcheck disable=SC2086  # OK is a list of assignments
  for p in NGINX APACHE; do
    run 1 "full tier, ${p} tested='${t}'" ${OK} FULL_TIER=true "${p}_CONF_TESTED=${t}"
    grep -q 'NOT TESTED' "${WORK}/out" || fail "full tier, ${p} tested='${t}': no NOT TESTED"
    run 0 "no full tier, ${p} tested='${t}'" ${OK} FULL_TIER=false "${p}_CONF_TESTED=${t}"
    grep -q '^::warning title=NOT TESTED::' "${WORK}/out" || fail "no full tier, ${p} tested='${t}': no warning"
  done
done
run 0 "full tier, both skipped by the path filter" APACHE_SPLIT=true FULL_TIER=true \
  NGINX_SYS_RESULT=skipped NGINX_CONF_RESULT=skipped NGINX_CONF_TESTED= \
  APACHE_SYS_RESULT=skipped APACHE_CONF_RESULT=skipped APACHE_CONF_TESTED=
# The variables of a pipeline that knows neither FULL_TIER nor the tested outputs.
# shellcheck disable=SC2086
run 0 "FULL_TIER and tested absent" ${OK} env -u FULL_TIER -u NGINX_CONF_TESTED -u APACHE_CONF_TESTED
grep -q '^::warning title=NOT TESTED::' "${WORK}/out" || fail "FULL_TIER and tested absent: no warning"
run 2 "FULL_TIER empty" APACHE_SPLIT=false FULL_TIER= NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
# APACHE_SPLIT itself.
run 2 "APACHE_SPLIT absent" NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
run 2 "APACHE_SPLIT empty" APACHE_SPLIT= NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success
run 2 "APACHE_SPLIT=yes" APACHE_SPLIT=yes NGINX_SYS_RESULT=success NGINX_CONF_RESULT=success

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} case(s) failed"
  exit 1
fi
echo "all cases passed"
