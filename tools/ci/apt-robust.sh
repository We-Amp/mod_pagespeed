#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# The pagespeed-optimizer and mod_pagespeed repositories carry identical
# copies of this file (tools/ci/apt-robust.sh); change both together.
#
# Make apt in CI survive a slow or intermittently failing Ubuntu archive.
#
# Usage: tools/ci/apt-robust.sh setup    write the retry/timeout config and,
#                                        when UBUNTU_MIRROR is set, point the
#                                        Ubuntu archive sources at it
#        tools/ci/apt-robust.sh update   setup, then apt-get update; fail when
#                                        any index failed to download, after
#                                        APT_RETRY_ATTEMPTS attempts
#        tools/ci/apt-robust.sh install [apt-get options...] <pkg>...
#                                        setup, then apt-get install -y
#                                        --no-install-recommends; on a
#                                        transient fetch failure (see
#                                        apt_install) run apt-get update and
#                                        retry, up to APT_RETRY_ATTEMPTS
#                                        attempts. Run update first: install
#                                        does not refresh the index before
#                                        its first attempt.
# Or source it and call apt_robust_setup / apt_update / apt_install.
#
# Env:   UBUNTU_MIRROR   base URL of an Ubuntu archive mirror (for example
#                        http://mirror.example.org/ubuntu). Empty by default:
#                        the sources are left as they are. Applied only when
#                        /etc/os-release says ID=ubuntu, and only to
#                        archive.ubuntu.com, security.ubuntu.com and cloud-region archive
#                        entries (azure.archive.ubuntu.com,
#                        us-east-2.ec2.archive.ubuntu.com, and so on) in
#                        /etc/apt/sources.list and the deb822
#                        /etc/apt/sources.list.d/ubuntu.sources;
#                        ports.ubuntu.com (arm64) and third-party sources are
#                        never touched.
#        APT_RETRY_ATTEMPTS  attempts of apt-get update, and of apt-get
#                            install (default 2)
#        APT_RETRY_DELAY     seconds before each retry, as a space-separated
#                            list used in order; the last value repeats
#                            (default 20; for example "30 90 180")
#
# Runs as root or through sudo. Exit: 0 ok, 1 apt-get update or install
# failed on every attempt (or install failed with a non-transient error, which
# is not retried), 2 usage.

apt_robust_sudo() {
  if [ "$(id -u)" -eq 0 ]; then "$@"; else sudo "$@"; fi
}

# Output of an apt-get run that a wait and a fresh index can cure: a failed
# download (a 404 on a superseded package after the archive published a newer
# one, a dropped connection, a name that did not resolve), an archive caught
# mid-sync ("Hash Sum mismatch", "File has unexpected size", "Mirror sync in
# progress?"), or the apt/dpkg lock held by another apt run past
# DPkg::Lock::Timeout. apt-get update can exit 0 or 100 with these. One
# alternative per message, each covered by tools/ci/test_apt_robust.sh.
APT_ROBUST_TRANSIENT_RE='^(W|E): Failed to fetch|^(W|E): Some index files failed|^(W|E): Unable to fetch some archives|404 +Not Found|Hash Sum mismatch|File has unexpected size|Mirror sync in progress|Temporary failure resolving|Could not get lock|Unable to acquire the dpkg frontend lock'

apt_robust_delay() { # attempt (1-based) -> seconds before the next attempt
  local -a delays
  read -r -a delays <<<"${APT_RETRY_DELAY:-20}"
  [ "${#delays[@]}" -gt 0 ] || delays=(20)
  printf '%s' "${delays[$1 - 1]:-${delays[${#delays[@]} - 1]}}"
}

# apt_robust_run LOG CMD...: run CMD (through sudo when not root) with its
# output shown as it comes and also written to LOG; returns CMD's exit status.
# Safe under a caller's set -e and pipefail, and sets no shell option.
apt_robust_run() {
  local log="$1" rc
  shift
  { _apt_robust_rc=0; apt_robust_sudo "$@" 2>&1 || _apt_robust_rc=$?; echo "${_apt_robust_rc}" >"${log}.rc"; } \
    | tee "${log}" || true
  rc="$(cat "${log}.rc" 2>/dev/null)" || rc=1
  return "${rc:-1}"
}

apt_robust_setup() {
  # Per-file retries cover a 503 or a reset on one index or package file; the
  # timeouts stop a stalled connection from hanging the job.
  printf 'Acquire::Retries "3";\nAcquire::http::Timeout "30";\nAcquire::https::Timeout "30";\n' \
    | apt_robust_sudo tee /etc/apt/apt.conf.d/80-ci-retries >/dev/null || return 1

  local mirror="${UBUNTU_MIRROR:-}"
  [ -n "${mirror}" ] || return 0
  local id
  # shellcheck disable=SC1091
  id="$(. /etc/os-release 2>/dev/null && printf '%s' "${ID:-}")"
  [ "${id}" = ubuntu ] || return 0
  local f
  for f in /etc/apt/sources.list /etc/apt/sources.list.d/ubuntu.sources; do
    [ -f "${f}" ] || continue
    apt_robust_sudo sed -i -E "s#https?://(([A-Za-z0-9.-]+\.)?archive|security)\.ubuntu\.com/ubuntu/?([[:space:]]|\$)#${mirror%/}/\\3#g" "${f}" || return 1
  done
  echo "apt-robust: Ubuntu archive sources point at ${mirror%/}/"
}

# apt-get update exits 0 when an index fails to download and then the
# install fails later with a misleading "Unable to locate package". Treat a
# failed index, or an archive caught mid-sync, as a failure here, retry per
# APT_RETRY_ATTEMPTS, and show what failed. The output streams as it comes.
apt_update() {
  local attempts="${APT_RETRY_ATTEMPTS:-2}" attempt rc delay tmp result=1
  tmp="$(mktemp -d)" || return 1
  for ((attempt = 1; attempt <= attempts; attempt++)); do
    rc=0
    apt_robust_run "${tmp}/out" apt-get -qq -o DPkg::Lock::Timeout=120 update || rc=$?
    if [ "${rc}" -eq 0 ] && ! grep -qE "${APT_ROBUST_TRANSIENT_RE}" "${tmp}/out"; then
      result=0
      break
    fi
    tail -n 12 "${tmp}/out" >&2
    if [ "${attempt}" -lt "${attempts}" ]; then
      delay="$(apt_robust_delay "${attempt}")"
      echo "apt-robust: apt-get update failed (exit ${rc} or a failed index), attempt ${attempt}/${attempts}; retrying in ${delay}s" >&2
      sleep "${delay}"
    fi
  done
  rm -rf "${tmp}"
  [ "${result}" -eq 0 ] \
    || echo "::error::apt-get update failed after ${attempts} attempts: an index could not be downloaded (see above)" >&2
  return "${result}"
}

# apt_install [apt-get options...] <pkg>...: apt-get install -y
# --no-install-recommends with the arguments as given. When a package file
# cannot be fetched because the local index went stale between update and
# install (the archive replaced the version it names, so the old .deb is a
# 404), the archive is mid-sync or the dpkg lock stayed busy, wait, run
# apt_update and retry, up to APT_RETRY_ATTEMPTS attempts. Any other failure
# ("Unable to locate package", a dpkg error) fails at once. The output streams
# as it comes; on a failure its last lines are repeated on stderr.
apt_install() {
  if [ "$#" -eq 0 ]; then
    echo "apt-robust: install needs at least one package" >&2
    return 2
  fi
  local attempts="${APT_RETRY_ATTEMPTS:-2}" attempt rc delay tmp result=1 why=exhausted
  tmp="$(mktemp -d)" || return 1
  for ((attempt = 1; attempt <= attempts; attempt++)); do
    rc=0
    apt_robust_run "${tmp}/out" env DEBIAN_FRONTEND=noninteractive \
      apt-get -o DPkg::Lock::Timeout=120 install -y --no-install-recommends "$@" || rc=$?
    if [ "${rc}" -eq 0 ]; then
      result=0
      break
    fi
    tail -n 12 "${tmp}/out" >&2
    if ! grep -qE "${APT_ROBUST_TRANSIENT_RE}" "${tmp}/out"; then
      echo "::error::apt-get install failed (exit ${rc}) and the error is not a transient fetch failure; not retrying" >&2
      why=permanent
      break
    fi
    if [ "${attempt}" -lt "${attempts}" ]; then
      delay="$(apt_robust_delay "${attempt}")"
      echo "apt-robust: apt-get install could not fetch a package (exit ${rc}), attempt ${attempt}/${attempts}; refreshing the index and retrying in ${delay}s" >&2
      sleep "${delay}"
      apt_update || { why=update; break; }
    fi
  done
  rm -rf "${tmp}"
  [ "${result}" -eq 0 ] || [ "${why}" != exhausted ] \
    || echo "::error::apt-get install failed after ${attempts} attempts: a package could not be fetched (see above)" >&2
  return "${result}"
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
  set -euo pipefail
  usage() { echo "usage: $0 setup|update|install [apt-get options...] <pkg>..." >&2; exit 2; }
  case "${1:-}" in
    setup) apt_robust_setup ;;
    update) apt_robust_setup && apt_update ;;
    install) shift; [ "$#" -gt 0 ] || usage; apt_robust_setup && apt_install "$@" ;;
    *) usage ;;
  esac
fi
