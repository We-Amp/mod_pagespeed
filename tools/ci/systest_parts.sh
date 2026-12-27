#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# The system tests of one server in parts that run side by side on one runner,
# each in a container of its own (test/system/pagespeed_test_framework/
# system_test_parts.py divides the test files and checks the result).
#
#   tools/ci/systest_parts.sh run <apache|nginx> [--without <test file>]
#       start the parts and wait for them; fails when one fails
#   tools/ci/systest_parts.sh report <apache|nginx> [--without <test file>]
#       print the logs one after the other, then check that every test ran
#       exactly once; also after a failed or cancelled run
#   tools/ci/systest_parts.sh clean
#       remove the containers of this job
#   tools/ci/systest_parts.sh count
#       print the number of parts and the limits of each
#
# --without leaves out a file that another job runs.
#
# The number of parts is the smallest of PARTS_MAX, the CPUs, and the memory
# divided by PART_MB, and at least 1. The parts share the memory equally. Part 1
# has the tests that need the CPU most and may use all CPUs; the others, which
# mostly wait, may use half of them together. On a build runner these are the
# runner's share of its host (slot-budget.sh); a hosted runner is a machine of
# its own, and keeps a quarter of its memory free. Elsewhere one container
# runs, without limits.
#
# A checkout from before the parts runs its tests undivided.
#
# Environment: DOCKER_IMAGE, CI_UID and CI_GID (default: the caller), RUNNER_TEMP,
# GITHUB_WORKSPACE, SYSTEST_DIAG_TAG (unique for the job, run and attempt: it
# names the containers), and what the tests take: PAGESPEED_DAEMON_LANE,
# PAGESPEED_SECONDARY_LANE, OPTIMIZER_LANE_BUILD, OPTIMIZER_LANE_OWNER.
# Logs, results and diagnostics: ${RUNNER_TEMP}/systest-parts. That is outside
# the checkout, because a test run fails when new files appear in the checkout.
set -uo pipefail

# shellcheck source=tools/ci/docker_pull_retry.sh
source "$(dirname "${BASH_SOURCE[0]}")/docker_pull_retry.sh"

PARTS_MAX=3
PART_MB=1600

part_count() { # sets PARTS, CPUS_1 (of part 1), CPUS_REST (of each other part), PART_MEM_MB
  local cpus="" mem=""
  PARTS=1; CPUS_1=""; CPUS_REST=""; PART_MEM_MB=""
  if [ "${RUNNER_ENVIRONMENT:-}" = github-hosted ]; then
    cpus="$(nproc)"
    mem="$(awk '/^MemTotal:/ { print int($2 / 1024 * 3 / 4) }' "${MEMINFO:-/proc/meminfo}")"
  else
    # shellcheck source=tools/ci/slot-budget.sh
    source "$(dirname "${BASH_SOURCE[0]}")/slot-budget.sh"
    slot_budget || return 1
    cpus="${SLOT_CPUS}"
    [ -n "${SLOT_MEM_GB}" ] && mem=$((SLOT_MEM_GB * 1024))
  fi
  if [ -z "${cpus}" ] || [ -z "${mem}" ]; then return 0; fi
  PARTS="${PARTS_MAX}"
  [ $((mem / PART_MB)) -lt "${PARTS}" ] && PARTS=$((mem / PART_MB))
  [ "${cpus}" -lt "${PARTS}" ] && PARTS="${cpus}"
  [ "${PARTS}" -lt 1 ] && PARTS=1
  CPUS_1="${cpus}"
  if [ "${PARTS}" -gt 1 ]; then
    CPUS_REST="$(awk -v c="${cpus}" -v n="${PARTS}" 'BEGIN { printf "%.3f", c / 2 / (n - 1) }')"
  fi
  PART_MEM_MB=$((mem / PARTS))
}

describe() {
  local cpus="${CPUS_1:-all}"
  [ "${PARTS}" -gt 1 ] && cpus="${CPUS_1} for part 1, ${CPUS_REST} for each other"
  echo "parts: ${PARTS}; CPUs: ${cpus}; memory of each: ${PART_MEM_MB:-all} MB"
}

container() { echo "ci-systest-${SYSTEST_DIAG_TAG:?}-$1"; }

remove_containers() {
  local k
  for k in $(seq 1 "${PARTS_MAX}"); do docker rm -f "$(container "p${k}")" >/dev/null 2>&1; done
  docker rm -f "$(container check)" >/dev/null 2>&1
  return 0
}

# As source_tree_entries in run_nginx_tests.sh: untracked files and empty folders.
checkout_entries() {
  { git -C "${GITHUB_WORKSPACE}" -c safe.directory="${GITHUB_WORKSPACE}" status --porcelain \
      --untracked-files=all 2>/dev/null | grep '^??'
    find "${GITHUB_WORKSPACE}" -mindepth 1 -maxdepth 3 -type d -empty \
      -not -path "${GITHUB_WORKSPACE}/.git*" 2>/dev/null
  } | sort
}

run() {
  local k rc status=0 divided=1 lane=() caps=() args=() pids=() before="" new
  part_count || return 1
  if [ ! -f "${GITHUB_WORKSPACE}/test/system/pagespeed_test_framework/system_test_parts.py" ]; then
    echo "::notice::this checkout predates the system test parts: one undivided run"
    divided=0; PARTS=1
    # Not the share of one of several parts.
    CPUS_1=""; CPUS_REST=""; PART_MEM_MB=""
  fi
  describe
  rm -rf "${DIR}" && mkdir -p "${DIR}" || return 1
  echo "${PARTS} ${divided}" > "${DIR}/parts"
  if [ "$(id -u)" = 0 ]; then chown "${CI_UID}:${CI_GID}" "${DIR}"; else chmod 1777 "${DIR}"; fi
  remove_containers

  if [ -n "${OPTIMIZER_LANE_BUILD:-}" ]; then
    lane=(-v "${OPTIMIZER_LANE_BUILD}:/optimizer-lane-build:ro"
          -e PAGESPEED_DAEMON_ARTIFACT_PIN_DIR=/optimizer-lane-build
          -e PAGESPEED_DAEMON_ARTIFACT_OWNER="${OPTIMIZER_LANE_OWNER}")
  fi
  # Named folders replace the run script's default -v; pytest.ini adds the other v.
  # No pytest cache: the parts share the checkout.
  args=(--verbosity=2 "${FOLDERS[@]}" -p no:cacheprovider)
  [ -n "${WITHOUT}" ] && args+=(--ignore="${WITHOUT}")
  if [ "${divided}" = 1 ]; then
    args+=(-p pagespeed_test_framework.system_test_parts)
  elif [ -n "${SKIP_COUNTS}" ] && [ -f "${GITHUB_WORKSPACE}/test/system/${SKIP_COUNTS}" ]; then
    args+=(-p pagespeed_test_framework.skip_counts)
    lane+=(-e PAGESPEED_SKIP_COUNTS="/workspace/test/system/${SKIP_COUNTS}")
  fi

  # The run script checks that the nginx tests with the secondary-port servers
  # leave nothing in the checkout. The parts share it, so there the check is
  # made here, once, after all of them.
  [ "${PARTS}" -gt 1 ] && [ "${SERVER}" = nginx ] && [ "${PAGESPEED_SECONDARY_LANE:-0}" != 0 ] \
    && before="$(checkout_entries; echo .)"
  docker_pull_retry "${DOCKER_IMAGE}" || return 1
  for k in $(seq 1 "${PARTS}"); do
    if [ -n "${CPUS_1}" ]; then
      caps=(--cpus="${CPUS_REST}" --memory="${PART_MEM_MB}m" --memory-swap="${PART_MEM_MB}m")
      [ "${k}" = 1 ] && caps[0]="--cpus=${CPUS_1}"
    fi
    docker run --rm --init --name "$(container "p${k}")" \
      ${caps[@]+"${caps[@]}"} \
      --user "${CI_UID}:${CI_GID}" \
      -v "${RUNNER_TEMP}/ci-passwd:/etc/passwd:ro" \
      --cap-add NET_BIND_SERVICE \
      --sysctl net.ipv4.ip_unprivileged_port_start=0 \
      -e HOME=/workspace -e USER=dev \
      -e SYSTEST_DIAG_TAG="${SYSTEST_DIAG_TAG}-p${k}" \
      -e PAGESPEED_SYSTEST_PART="${k}/${PARTS}" \
      -e PAGESPEED_SYSTEST_PART_DIR=/systest-parts \
      -e GITHUB_RUN_ID -e GITHUB_RUN_ATTEMPT \
      -e PAGESPEED_DAEMON_LANE -e PAGESPEED_SECONDARY_LANE \
      ${lane[@]+"${lane[@]}"} \
      -e PATH=/opt/llvm/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin \
      -v "${DIR}:/systest-parts" \
      -v "${GITHUB_WORKSPACE}:/workspace" \
      -w /workspace \
      "${DOCKER_IMAGE}" \
      bash -c '
        # Do not let a failing test run end this script before the
        # diagnostics: save the exit status, run the collector (crash lines
        # into the log; on failure one tarball of an allow-list of logs, see
        # tools/ci/collect-systest-diagnostics.sh; it always exits 0), then
        # exit with the saved status.
        server="$1"; script="$2"; shift 2
        rc=0
        "./test/system/${script}" --skip-build "$@" || rc=$?
        bash tools/ci/collect-systest-diagnostics.sh "${server}" "$rc" /systest-parts || true
        exit "$rc"
      ' part "${SERVER}" "${SCRIPT}" "${args[@]}" > "${DIR}/part-${k}.log" 2>&1 &
    pids[k]=$!
  done
  for k in $(seq 1 "${PARTS}"); do
    rc=0
    wait "${pids[k]}" || rc=$?
    echo "${rc}" > "${DIR}/part-${k}.rc"
    echo "part ${k} of ${PARTS} ended with status ${rc} after ${SECONDS} s"
    [ "${rc}" = 0 ] || status=1
  done
  if [ -n "${before}" ]; then
    new="$(comm -13 <(echo "${before}" | sort) <({ checkout_entries; echo .; } | sort))"
    if [ -n "${new}" ]; then
      echo "::error::the ${SERVER} system tests left new entries in the checkout:"
      echo "${new}"
      status=1
    fi
  fi
  return "${status}"
}

report() {
  local k rc status=0 parts divided args=()
  if ! read -r parts divided < "${DIR}/parts"; then
    echo "::error::the system tests did not start"
    return 1
  fi
  for k in $(seq 1 "${parts}"); do
    rc="$(cat "${DIR}/part-${k}.rc" 2>/dev/null || echo none)"
    echo "::group::Part ${k} of ${parts}, exit status ${rc}"
    cat "${DIR}/part-${k}.log" || true
    echo "::endgroup::"
    if [ "${rc}" != 0 ]; then
      echo "::error::part ${k} of ${parts} of the ${SERVER} system tests failed (exit status ${rc})"
      grep -aE '^(FAILED|ERROR) ' "${DIR}/part-${k}.log" || true
      status=1
    fi
  done
  [ "${divided}" = 1 ] || return "${status}"
  args=(--server "${SERVER}" --parts "${parts}" --dir /systest-parts)
  [ -n "${WITHOUT}" ] && args+=(--ignore "${WITHOUT}")
  [ -n "${SKIP_COUNTS}" ] && args+=(--skip-counts "${SKIP_COUNTS}")
  docker rm -f "$(container check)" >/dev/null 2>&1
  docker_pull_retry "${DOCKER_IMAGE}" || return 1
  docker run --rm --init --name "$(container check)" --network none \
    --user "${CI_UID}:${CI_GID}" \
    -v "${RUNNER_TEMP}/ci-passwd:/etc/passwd:ro" \
    -e HOME=/tmp -e PYTHONDONTWRITEBYTECODE=1 -e GITHUB_RUN_ID -e GITHUB_RUN_ATTEMPT \
    -v "${DIR}:/systest-parts:ro" \
    -v "${GITHUB_WORKSPACE}:/workspace:ro" \
    -w /workspace/test/system \
    "${DOCKER_IMAGE}" \
    python3 -m pagespeed_test_framework.system_test_parts "${args[@]}" "${FOLDERS[@]}" || status=1
  return "${status}"
}

usage() { echo "usage: $0 run|report <apache|nginx> [--without <test file>] | clean | count" >&2; exit 2; }

DIR="${RUNNER_TEMP:-}/systest-parts"
CI_UID="${CI_UID:-$(id -u)}"
CI_GID="${CI_GID:-$(id -g)}"
command="${1:-}"
case "${command}" in
  clean) remove_containers; exit 0 ;;
  count) part_count || exit 1
         describe; exit 0 ;;
  run|report) ;;
  *) usage ;;
esac
[ -n "${RUNNER_TEMP:-}" ] || { echo "RUNNER_TEMP is not set" >&2; exit 2; }
SERVER="${2:-}"
SKIP_COUNTS=""
case "${SERVER}" in
  apache) SCRIPT=run_system_tests.sh; FOLDERS=(automatic/ system/) ;;
  nginx)
    SCRIPT=run_nginx_tests.sh; FOLDERS=(automatic/ system/ nginx/)
    # As run_nginx_tests.sh does for a full run with the secondary-port
    # servers and without the daemon lane.
    if [ "${PAGESPEED_SECONDARY_LANE:-0}" = require ] && [ "${PAGESPEED_DAEMON_LANE:-0}" = 0 ]; then
      SKIP_COUNTS=nginx/skip_counts.txt
    fi ;;
  *) usage ;;
esac
WITHOUT=""
if [ $# -gt 2 ]; then
  { [ $# -eq 4 ] && [ "$3" = --without ]; } || usage
  WITHOUT="$4"
fi
"${command}"
