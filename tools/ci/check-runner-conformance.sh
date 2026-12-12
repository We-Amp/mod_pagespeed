#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Runner conformance gate for the Linux build runner classes. It runs as the
# first step after the checkout of every build-runner job, so a host whose
# tools or environment have drifted from the contract in
# docs/ci/runner-environment.md fails in seconds with an infrastructure
# message instead of failing tests later. The Windows twin is
# tools/ci/Check-RunnerConformance.ps1.
#
# Usage: tools/ci/check-runner-conformance.sh --class heavy|light|light-native
#                                             [--docker] [--bazel]
#   --docker  the job runs containers: the docker CLI must reach its daemon
#   --bazel   the job runs Bazel on the host: bazel, bazelisk or npm (which
#             installs bazelisk) must be on PATH
#
# Failures: only what a job step or script would fail on anyway:
#   * bash, git and tar on PATH (every job);
#   * zstd when the vendor tarball channel is configured (CI_VENDOR_DIR or a
#     hub ssh target), ssh and rsync when a hub ssh target is configured;
#   * CI_SLOT_CPUS and CI_SLOT_MEM_GB, when set, are positive integers
#     (tools/ci/slot-budget.sh fails the job later otherwise);
#   * --bazel: the host-side "Ensure bazel" step needs bazel or npm;
#   * --docker: the daemon answers one `docker info` within 10 s, as
#     tools/ci/docker-preflight.sh in the optimizer expects.
# Warnings only (a contract without a job line that enforces it):
#   * free space on the workspace file system below CI_MIN_FREE_GB
#     (default 10) GiB;
#   * light-native: the host is a WSL guest (the Apache system tests time
#     out there, docs/ci/pipelines.md).
# The checks are local and bounded: no network, under a second on a healthy
# runner (up to 10 s when the daemon does not answer).
#
# Every failure prints one line
#   ::error title=Runner nonconformant::INFRA: runner nonconformant: <what> ...
# and every warning one ::warning line; each also goes to the job summary.
# Exit 1 after all checks ran when any check failed; warnings alone exit 0.
# No variable value is printed. On a hosted runner the script does nothing.
#
# Test hooks: CONFORMANCE_OSRELEASE_FILE (default
# /proc/sys/kernel/osrelease), CONFORMANCE_DOCKER_TIMEOUT (default 10).
# Self-test: tools/ci/test_check_runner_conformance.sh.

set -uo pipefail

class=""
want_docker=false
want_bazel=false
while [ $# -gt 0 ]; do
  case "$1" in
    --class) class="${2:-}"; shift 2 || { echo "--class needs a value" >&2; exit 2; } ;;
    --class=*) class="${1#--class=}"; shift ;;
    --docker) want_docker=true; shift ;;
    --bazel) want_bazel=true; shift ;;
    -h | --help) sed -n '5,37p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done
case "${class}" in
  heavy | light | light-native) ;;
  *) echo "usage: $0 --class heavy|light|light-native [--docker] [--bazel]" >&2; exit 2 ;;
esac

if [ "${RUNNER_ENVIRONMENT:-}" = "github-hosted" ]; then
  echo "runner conformance: hosted runner, nothing to check"
  exit 0
fi

runner="${RUNNER_NAME:-unknown}"
failures=0
warnings=0
checks=0

fail() {
  failures=$((failures + 1))
  echo "::error title=Runner nonconformant::INFRA: runner nonconformant: $* (runner ${runner}, class ${class}). Not a failure of the change; see docs/ci/runner-environment.md."
  if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    echo "- INFRA: runner nonconformant: $* (runner \`${runner}\`, class \`${class}\`)" >> "${GITHUB_STEP_SUMMARY}" 2> /dev/null || true
  fi
}

warn() {
  warnings=$((warnings + 1))
  echo "::warning title=Runner conformance::runner conformance: $* (runner ${runner}, class ${class}). See docs/ci/runner-environment.md."
  if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    echo "- WARN: runner conformance: $* (runner \`${runner}\`, class \`${class}\`)" >> "${GITHUB_STEP_SUMMARY}" 2> /dev/null || true
  fi
}

need_tool() { # <tool> <why>
  checks=$((checks + 1))
  command -v "$1" > /dev/null 2>&1 || fail "'$1' is not on PATH ($2)"
}

is_pos_int() { [[ "$1" =~ ^[1-9][0-9]{0,5}$ ]]; }

# Tools every job uses.
need_tool bash "every job step"
need_tool git "the checkout and the change detection"
need_tool tar "vendor and bundle extraction"

# Facilities that a runner turns on through its environment.
hub=false
if [ -n "${CI_HUB_SSH:-}" ] || [ -n "${CI_HUB_ADDR:-}" ] || [ -n "${CI_HUB_HOST:-}" ]; then hub=true; fi
if [ -n "${CI_VENDOR_DIR:-}" ] || [ "${hub}" = true ]; then
  need_tool zstd "the vendor tarball channel is configured"
fi
if [ "${hub}" = true ]; then
  need_tool ssh "a CI hub target is configured"
  need_tool rsync "a CI hub target is configured"
fi

for v in CI_SLOT_CPUS CI_SLOT_MEM_GB; do
  checks=$((checks + 1))
  val="${!v:-}"
  if [ -n "${val}" ] && ! is_pos_int "${val}"; then
    fail "${v} is set but is not a positive integer"
  fi
done

# Free space where the job writes.
checks=$((checks + 1))
floor="${CI_MIN_FREE_GB:-10}"
is_pos_int "${floor}" || floor=10
where="${GITHUB_WORKSPACE:-$PWD}"
avail_kb="$(df -Pk "${where}" 2> /dev/null | awk 'NR==2 {print $4}')"
if [[ "${avail_kb}" =~ ^[0-9]+$ ]]; then
  avail_gb=$((avail_kb / 1024 / 1024))
  if [ "${avail_gb}" -lt "${floor}" ]; then
    warn "only ${avail_gb} GiB free on the workspace file system, below the floor of ${floor} GiB"
  fi
else
  warn "cannot read the free space of the workspace file system"
fi

# light-native: never a WSL guest.
if [ "${class}" = "light-native" ]; then
  checks=$((checks + 1))
  osrel_file="${CONFORMANCE_OSRELEASE_FILE:-/proc/sys/kernel/osrelease}"
  if grep -qiE 'microsoft|wsl' "${osrel_file}" 2> /dev/null; then
    warn "a fleet-light-native runner runs in a WSL guest; that class is for native Linux hosts only"
  fi
fi

if [ "${want_bazel}" = true ]; then
  checks=$((checks + 1))
  if ! command -v bazel > /dev/null 2>&1 && ! command -v bazelisk > /dev/null 2>&1 \
    && ! command -v npm > /dev/null 2>&1; then
    fail "none of bazel, bazelisk or npm is on PATH (the host-side Bazel step needs one)"
  fi
fi

if [ "${want_docker}" = true ]; then
  checks=$((checks + 1))
  if ! command -v docker > /dev/null 2>&1; then
    fail "'docker' is not on PATH (the job runs containers)"
  else
    secs="${CONFORMANCE_DOCKER_TIMEOUT:-10}"
    is_pos_int "${secs}" || secs=10
    timeout "${secs}" docker info --format '{{.ServerVersion}}' > /dev/null 2>&1 \
      || fail "the docker daemon does not answer within ${secs} s"
  fi
fi

if [ "${failures}" -gt 0 ]; then
  echo "runner conformance: ${failures} of ${checks} checks failed on runner ${runner} (class ${class})"
  exit 1
fi
echo "runner conformance ok: ${checks} checks, ${warnings} warnings, class ${class}"
