#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Hermetic self-test for tools/ci/check-runner-conformance.sh. Each case
# builds a fake runner: a PATH of stub tools and a set of environment
# variables, then checks the exit status and the INFRA lines. No docker, no
# network.

set -uo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
script="${here}/check-runner-conformance.sh"
tmp="$(mktemp -d)"
trap 'rm -rf "${tmp}"' EXIT

pass=0
failed=0

# Host utilities the script needs besides the tools it checks for.
base="${tmp}/base"
mkdir -p "${base}"
for u in awk df grep sed sleep cat dirname; do
  p="$(command -v "${u}")" || { echo "missing host utility ${u}" >&2; exit 1; }
  ln -s "${p}" "${base}/${u}"
done

# mkbin <dir> <tool...>: stub tools that succeed.
mkbin() {
  local d="$1"
  shift
  mkdir -p "${d}"
  local t
  for t in "$@"; do
    printf '#!/bin/sh\nexit 0\n' > "${d}/${t}"
    chmod +x "${d}/${t}"
  done
}

# A stub docker whose daemon is down, and a timeout that just runs the command.
mkdir -p "${tmp}/deaddocker"
printf '#!/bin/sh\nexit 1\n' > "${tmp}/deaddocker/docker"
chmod +x "${tmp}/deaddocker/docker"
printf '#!/bin/sh\nshift\nexec "$@"\n' > "${base}/timeout"
chmod +x "${base}/timeout"

printf '6.8.0-49-generic\n' > "${tmp}/native"
printf '6.6.87.2-microsoft-standard-WSL2\n' > "${tmp}/wsl"

# run_case <name> <want rc> <want pattern or -> <PATH dirs> -- <env...> -- <args...>
run_case() {
  local name="$1" want_rc="$2" want_pat="$3" dirs="$4"
  shift 4
  [ "$1" = "--" ] && shift
  local envs=()
  while [ $# -gt 0 ] && [ "$1" != "--" ]; do envs+=("$1"); shift; done
  [ "${1:-}" = "--" ] && shift
  local summary="${tmp}/summary-${name}"
  : > "${summary}"
  local out rc
  out="$(env -i PATH="${dirs}:${base}" HOME="${tmp}" GITHUB_WORKSPACE="${tmp}" \
    GITHUB_STEP_SUMMARY="${summary}" RUNNER_NAME=fake-01 \
    CONFORMANCE_OSRELEASE_FILE="${tmp}/native" CONFORMANCE_DOCKER_BUDGET=1 \
    ${envs[@]+"${envs[@]}"} /bin/bash "${script}" "$@" 2>&1)"
  rc=$?
  local ok=true
  [ "${rc}" -eq "${want_rc}" ] || ok=false
  if [ "${want_pat}" != "-" ]; then
    grep -q -- "${want_pat}" <<< "${out}" || ok=false
    if [ "${want_rc}" -eq 0 ]; then
      # A warning: annotated and summarized, never an error.
      grep -q -- "::warning title=Runner conformance::" <<< "${out}" || ok=false
      grep -q -- "WARN: runner conformance" "${summary}" || ok=false
    else
      grep -q -- "INFRA: runner nonconformant" "${summary}" || ok=false
    fi
  fi
  if [ "${want_rc}" -eq 0 ] && grep -q "::error" <<< "${out}"; then ok=false; fi
  if [ "${ok}" = true ]; then
    pass=$((pass + 1))
  else
    failed=$((failed + 1))
    echo "FAIL ${name}: rc=${rc} (want ${want_rc}), pattern '${want_pat}'"
    printf '%s\n' "${out}" | sed 's/^/    /'
  fi
}

good="${tmp}/good"
mkbin "${good}" bash git tar zstd ssh rsync docker bazel npm

run_case conformant 0 - "${good}" -- -- --class heavy --docker --bazel
run_case conformant-light 0 - "${good}" -- CI_SLOT_CPUS=4 CI_SLOT_MEM_GB=5 -- --class light --docker
run_case hosted-skips 0 - "${tmp}/none" -- RUNNER_ENVIRONMENT=github-hosted -- --class heavy --docker --bazel

nogit="${tmp}/nogit"
mkbin "${nogit}" bash tar docker
run_case no-git 1 "::error title=Runner nonconformant::INFRA: runner nonconformant: 'git' is not on PATH" "${nogit}" -- -- --class heavy

nozstd="${tmp}/nozstd"
mkbin "${nozstd}" bash git tar ssh rsync
run_case hub-needs-zstd 1 "'zstd' is not on PATH" "${nozstd}" -- CI_HUB_SSH=x -- --class heavy
run_case no-hub-no-zstd 0 - "${nozstd}" -- -- --class heavy

nossh="${tmp}/nossh"
mkbin "${nossh}" bash git tar zstd
run_case hub-needs-ssh 1 "'ssh' is not on PATH" "${nossh}" -- CI_HUB_ADDR=x -- --class heavy

run_case bad-slot 1 "CI_SLOT_CPUS is set but is not a positive integer" "${good}" -- CI_SLOT_CPUS=four -- --class light
run_case disk-floor-warns 0 "below the floor of 999999 GiB" "${good}" -- CI_MIN_FREE_GB=999999 -- --class heavy

run_case native-on-wsl-warns 0 "runs in a WSL guest" "${good}" -- CONFORMANCE_OSRELEASE_FILE="${tmp}/wsl" -- --class light-native
run_case light-on-wsl-ok 0 - "${good}" -- CONFORMANCE_OSRELEASE_FILE="${tmp}/wsl" -- --class light

nobazel="${tmp}/nobazel"
mkbin "${nobazel}" bash git tar
run_case no-bazel 1 "none of bazel, bazelisk or npm" "${nobazel}" -- -- --class heavy --bazel
run_case bazel-not-asked 0 - "${nobazel}" -- -- --class heavy

run_case no-docker 1 "'docker' is not on PATH" "${nobazel}" -- -- --class heavy --docker
run_case docker-down 1 "the docker daemon did not answer within 1 s (1 attempts)" "${tmp}/deaddocker:${nobazel}" -- -- --class light --docker

# A daemon that answers on a later attempt passes.
mkdir -p "${tmp}/flakydocker"
printf '#!/bin/sh\nif [ -f "%s" ]; then exit 0; fi\n: > "%s"\nexit 1\n' "${tmp}/flaky-seen" "${tmp}/flaky-seen" > "${tmp}/flakydocker/docker"
chmod +x "${tmp}/flakydocker/docker"
run_case docker-later-attempt 0 - "${tmp}/flakydocker:${nobazel}" -- CONFORMANCE_DOCKER_BUDGET=10 CONFORMANCE_DOCKER_GAP=0 -- --class light --docker
if [ -f "${tmp}/flaky-seen" ]; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "FAIL docker-later-attempt: the first attempt never ran"; fi

# Modes (RUNNER_CONFORMANCE). mode_run <value> <args...>: output in $out, status in $rc.
mode_run() {
  local v="$1"
  shift
  : > "${tmp}/summary-mode"
  out="$(env -i PATH="${nogit}:${base}" HOME="${tmp}" GITHUB_WORKSPACE="${tmp}" GITHUB_STEP_SUMMARY="${tmp}/summary-mode" \
    CONFORMANCE_OSRELEASE_FILE="${tmp}/native" RUNNER_CONFORMANCE="${v}" /bin/bash "${script}" "$@" 2>&1)"
  rc=$?
}
check() { # <name> <0 = ok>
  if [ "$2" -eq 0 ]; then
    pass=$((pass + 1))
  else
    failed=$((failed + 1))
    echo "FAIL $1"
    printf '%s\n' "${out}" | sed 's/^/    /'
  fi
}
# warn: the would-fail line is a warning, the summary keeps the INFRA line, exit 0.
mode_run warn --class heavy
r=0
[ "${rc}" -eq 0 ] || r=1
grep -q "::warning title=Runner nonconformant (not enforced)::INFRA: runner nonconformant: 'git' is not on PATH" <<< "${out}" || r=1
grep -q "1 of [0-9]* checks would fail (not enforced)" <<< "${out}" || r=1
if grep -q '::error' <<< "${out}"; then r=1; fi
grep -q "INFRA: runner nonconformant" "${tmp}/summary-mode" || r=1
check mode-warn "${r}"
# warn never exits non-zero, not even on bad usage.
mode_run warn --class nope
r=0
[ "${rc}" -eq 0 ] || r=1
check mode-warn-bad-usage "${r}"
# Matched case-insensitively after trimming.
mode_run ' WaRn ' --class heavy
r=0
[ "${rc}" -eq 0 ] || r=1
grep -q 'not enforced' <<< "${out}" || r=1
check mode-warn-case "${r}"
# off: one line, nothing checked.
mode_run OFF --class heavy
r=0
[ "${rc}" -eq 0 ] || r=1
grep -q '^runner conformance: off' <<< "${out}" || r=1
[ "$(grep -c . <<< "${out}")" -eq 1 ] || r=1
check mode-off "${r}"
# enforce, explicit and empty.
mode_run enforce --class heavy
r=0
[ "${rc}" -eq 1 ] || r=1
grep -q "::error title=Runner nonconformant::" <<< "${out}" || r=1
check mode-enforce "${r}"
mode_run '' --class heavy
r=0
[ "${rc}" -eq 1 ] || r=1
check mode-empty-enforces "${r}"
# Unknown value: enforce, plus a warning naming the accepted values.
mode_run enforced --class heavy
r=0
[ "${rc}" -eq 1 ] || r=1
grep -q "::warning title=Runner conformance::runner conformance: RUNNER_CONFORMANCE has an unknown value; accepted: enforce, warn, off" <<< "${out}" || r=1
grep -q "::error title=Runner nonconformant::" <<< "${out}" || r=1
check mode-unknown-enforces "${r}"

# Every failure is reported, not only the first.
out="$(env -i PATH="${nobazel}:${base}" HOME="${tmp}" GITHUB_WORKSPACE="${tmp}" CONFORMANCE_DOCKER_BUDGET=1 \
  CONFORMANCE_OSRELEASE_FILE="${tmp}/wsl" CI_SLOT_MEM_GB=0 /bin/bash "${script}" --class light-native --docker --bazel 2>&1)"
n="$(grep -c '::error' <<< "${out}")"
w="$(grep -c '::warning' <<< "${out}")"
if [ "${n}" -eq 3 ] && [ "${w}" -eq 1 ]; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "FAIL all-reported: ${n} errors (want 3), ${w} warnings (want 1)"; printf '%s\n' "${out}"; fi

# Warnings alone never fail the step.
out="$(env -i PATH="${good}:${base}" HOME="${tmp}" GITHUB_WORKSPACE="${tmp}" CI_MIN_FREE_GB=999999 \
  CONFORMANCE_OSRELEASE_FILE="${tmp}/wsl" /bin/bash "${script}" --class light-native --docker 2>&1)"
rc=$?
w="$(grep -c '::warning' <<< "${out}")"
if [ "${rc}" -eq 0 ] && [ "${w}" -eq 2 ] && grep -q '2 warnings' <<< "${out}"; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "FAIL warnings-only: rc=${rc}, ${w} warnings"; printf '%s\n' "${out}"; fi

# Bad usage is exit 2, not a nonconformant runner.
env -i PATH="${good}:${base}" /bin/bash "${script}" --class windows > /dev/null 2>&1
if [ $? -eq 2 ]; then pass=$((pass + 1)); else failed=$((failed + 1)); echo "FAIL bad-class: want exit 2"; fi

echo "check-runner-conformance self-test: ${pass} passed, ${failed} failed"
[ "${failed}" -eq 0 ]
