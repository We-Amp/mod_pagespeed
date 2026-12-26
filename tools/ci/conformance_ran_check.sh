#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# HTML cache conformance ran where the system tests ran: the step of the
# hosted check job in .github/workflows/pipeline-pr.yml that compares the
# result of each port's system-test job (S) with the result of its HTML cache
# conformance job (C). The two jobs share their path filter, needs and
# runner route, so they run or skip together.
#
# Usage: conformance_ran_check.sh   (inputs from the environment)
#   NGINX_SYS_RESULT, NGINX_CONF_RESULT    needs.<job>.result of the nginx pair
#   APACHE_SYS_RESULT, APACHE_CONF_RESULT  the same for Apache
#   APACHE_SPLIT  true: the Apache table runs in its own job, so the Apache
#                 pair is checked like the nginx one (an empty result fails);
#                 false: the table still runs inside the Apache system-test
#                 job, and the Apache results are not read.
#   NGINX_CONF_TESTED, APACHE_CONF_TESTED  the conformance job's `tested`
#                 output: true when its rows ran and passed
#   FULL_TIER     true or false: the run carries the full tier. Absent counts
#                 as false: a pull request runs the pipeline of master, which
#                 may not set it yet, with its own copy of this script.
#
# Per checked port:
#   S = success and C != success      fails: the table had to run (on a hosted
#                                     runner it passes its lane-off check);
#   C = success and not tested        no row ran: fails when FULL_TIER is true,
#                                     otherwise passes with a NOT TESTED warning;
#   S = skipped and C != skipped, or
#   C = skipped and S != skipped      fails: the jobs' if: or needs drifted;
#   any other pair of known results   passes (both skipped is the filter off;
#                                     a failure or cancellation already fails
#                                     the CI gate).
# A result outside success, failure, cancelled and skipped (an empty one
# included) fails.
#
# Exit status: 0 pass, 1 fail, 2 usage error (APACHE_SPLIT or FULL_TIER
# not true or false).
# Self-test: tools/ci/test_conformance_ran_check.sh

set -uo pipefail

status=0

check() { # <port> <S> <C> <tested>
  local port="$1" s="$2" c="$3" tested="$4" r
  for r in "${s}" "${c}"; do
    case "${r}" in
      success|failure|cancelled|skipped) ;;
      *)
        echo "::error::${port}: system tests '${s}', HTML cache conformance '${c}': '${r}' is not a job result"
        status=1
        return ;;
    esac
  done
  if [ "${s}" = success ] && [ "${c}" != success ]; then
    echo "::error::${port}: the system tests passed but HTML cache conformance is '${c}'; the table must run where the system tests run"
    status=1
  elif { [ "${s}" = skipped ] && [ "${c}" != skipped ]; } || { [ "${c}" = skipped ] && [ "${s}" != skipped ]; }; then
    echo "::error::${port}: system tests '${s}', HTML cache conformance '${c}': the two jobs must run or skip together"
    status=1
  elif [ "${c}" = success ] && [ "${tested}" != true ]; then
    if [ "${FULL_TIER}" = true ]; then
      echo "::error::${port}: NOT TESTED: the HTML cache conformance job passed without running a row; the full tier needs the table"
      status=1
    else
      echo "::warning title=NOT TESTED::${port}: the HTML cache conformance job ran no row (no optimizer lane on this runner)"
    fi
  else
    echo "${port}: system tests '${s}', HTML cache conformance '${c}': ok"
  fi
}

case "${APACHE_SPLIT:-}" in
  true|false) ;;
  *) echo "::error::APACHE_SPLIT='${APACHE_SPLIT:-}': want true or false"; exit 2 ;;
esac
FULL_TIER="${FULL_TIER-false}"
case "${FULL_TIER}" in
  true|false) ;;
  *) echo "::error::FULL_TIER='${FULL_TIER}': want true or false"; exit 2 ;;
esac

check nginx "${NGINX_SYS_RESULT:-}" "${NGINX_CONF_RESULT:-}" "${NGINX_CONF_TESTED:-}"
if [ "${APACHE_SPLIT}" = true ]; then
  check Apache "${APACHE_SYS_RESULT:-}" "${APACHE_CONF_RESULT:-}" "${APACHE_CONF_TESTED:-}"
else
  echo "Apache: the table runs inside the system-test job (APACHE_SPLIT=false); not checked"
fi
exit "${status}"
