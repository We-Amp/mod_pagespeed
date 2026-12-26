#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Safe docker network handling for CI jobs on hosts shared by many jobs.
#
#   docker-net.sh create <name>   reap stale ci-net-* networks, then create
#                                 <name>; fails loudly if the create fails
#   docker-net.sh reap-stale      remove leaked ci-net-* networks only
#   docker-net.sh selftest        prove the reap filters on scratch networks
#
# A network is reaped only when ALL hold: its name starts with the prefix
# (default ci-net-), it has no connected containers, and it was created more
# than CI_NET_MAX_AGE_SECS ago (default 7200), so a concurrent job's fresh,
# not-yet-attached network is never touched. The one other name reaped, under
# the same conditions, is keep-selftest-<number>-old with the self-test's own
# label: earlier self-tests left it behind when they were killed. Nothing else
# is removed and nothing is pruned. Set CI_NET_REUSE=1 to let create accept an existing
# network of that name.
set -u

# shellcheck source=tools/ci/docker_pull_retry.sh
source "$(dirname "${BASH_SOURCE[0]}")/docker_pull_retry.sh"

PREFIX="${CI_NET_PREFIX:-ci-net-}"
MAX_AGE="${CI_NET_MAX_AGE_SECS:-7200}"
LEFT_PREFIX="keep-selftest-"

reap_stale() {
  local now id name n created ts age
  # The optional first argument (epoch seconds) is the reference time; only
  # the self-test passes it, so its age checks do not depend on how slow the
  # daemon is. It is never read from the environment.
  now=${1:-$(date +%s)}
  case "$now" in ''|*[!0-9]*) echo "reap_stale: bad reference time '$now'" >&2; return 1 ;; esac
  # --filter name= is a substring match; the prefix is re-checked below.
  for id in $(docker network ls -q --filter "name=${PREFIX}" 2>/dev/null
              docker network ls -q --filter "name=${LEFT_PREFIX}" --filter label=ci-net-selftest=1 2>/dev/null); do
    name=$(docker network inspect -f '{{.Name}}' "$id" 2>/dev/null) || continue
    case "$name" in "${PREFIX}"*|"${LEFT_PREFIX}"[0-9]*-old) ;; *) continue ;; esac
    n=$(docker network inspect -f '{{len .Containers}}' "$id" 2>/dev/null) || continue
    [ "$n" = 0 ] || continue
    # json gives RFC3339 (the plain value prints Go's "+0000 UTC" form).
    created=$(docker network inspect -f '{{json .Created}}' "$id" 2>/dev/null) || continue
    created=${created//\"/}
    # Unparsable timestamp: leave the network alone.
    ts=$(date -d "$created" +%s 2>/dev/null) || continue
    age=$((now - ts))
    [ "$age" -gt "$MAX_AGE" ] || continue
    if docker network rm "$id" >/dev/null 2>&1; then
      echo "reaped stale network ${name} (0 endpoints, age ${age}s)"
    else
      echo "::warning::could not remove stale network ${name}"
    fi
  done
  return 0
}

create() {
  local name=${1:?usage: docker-net.sh create <name>} out
  reap_stale
  if out=$(docker network create "$name" 2>&1); then
    return 0
  fi
  if [ "${CI_NET_REUSE:-0}" = 1 ] && docker network inspect "$name" >/dev/null 2>&1; then
    echo "network ${name} already exists; reusing it"
    return 0
  fi
  echo "::error::docker network create ${name} failed: ${out}. Likely cause: the docker address pools are exhausted by leaked ci-net-* networks on this host (see 'docker network ls'); stale ones are reaped automatically after ${MAX_AGE}s."
  return 1
}

selftest() {
  local p="ci-net-selftest-$$-" fail=0 img=${SELFTEST_IMAGE:-}
  SELFTEST_CID=""
  local old="${p}old" busy="${p}busy" fresh="${p}fresh"
  # Every name here starts with ci-net-, so what a killed self-test leaves is
  # reaped later. This one must not match the prefixes set below.
  local other="ci-net-selftest-keep-$$-old"
  PREFIX="$p"
  LEFT_PREFIX="ci-net-selftest-left-$$-"
  # Ages are judged against a pinned clock (the fresh network's creation time
  # plus one second), not the wall clock: on a loaded host the daemon can
  # take a minute to answer, which aged the fresh network past any
  # wall-clock margin. The old networks predate the fresh one by at least the
  # sleep below, so with MAX_AGE=10 both sides keep about ten seconds of slack.
  MAX_AGE=10
  cleanup() {
    [ -n "${SELFTEST_CID:-}" ] && docker rm -f "$SELFTEST_CID" >/dev/null 2>&1
    docker network rm "${SELFTEST_NETS[@]}" >/dev/null 2>&1
    return 0
  }
  SELFTEST_NETS=("$old" "$busy" "$fresh" "$other")
  trap cleanup EXIT
  for nw in "$old" "$busy" "$other"; do
    docker network create --label ci-net-selftest=1 "$nw" >/dev/null || return 1
  done
  if [ -n "$img" ]; then
    docker_pull_retry "$img" || return 1
    SELFTEST_CID=$(docker run -d --network "$busy" "$img" sleep 120) || return 1
  fi
  sleep 20
  docker network create --label ci-net-selftest=1 "$fresh" >/dev/null || return 1
  local fts
  fts=$(docker network inspect -f '{{json .Created}}' "$fresh") || return 1
  fts=$(date -d "${fts//\"/}" +%s) || return 1
  reap_stale "$((fts + 1))"
  has() { docker network inspect "$1" >/dev/null 2>&1; }
  has "$old" && { echo "selftest FAIL: old empty network survived"; fail=1; }
  has "$fresh" || { echo "selftest FAIL: fresh network was reaped"; fail=1; }
  has "$other" || { echo "selftest FAIL: non-matching name was reaped"; fail=1; }
  if [ -n "$img" ]; then
    has "$busy" || { echo "selftest FAIL: network with an endpoint was reaped"; fail=1; }
  fi
  [ "$fail" = 0 ] && echo "selftest ok"
  return "$fail"
}

case "${1:-}" in
  create) shift; create "$@" ;;
  reap-stale) reap_stale ;;
  selftest) selftest ;;
  *) echo "usage: docker-net.sh create <name> | reap-stale | selftest" >&2; exit 2 ;;
esac
