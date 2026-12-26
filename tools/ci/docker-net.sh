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
# network of that name, and CI_NET_REAP=0 to let create reap nothing (for
# scripts that promise to touch only their own networks).
#
# Networks get a /24 of their own from the block NET_BLOCK. Docker's default pools
# hold only about 30 networks for a whole host; once they are used up, every
# later create on that host fails.
set -u

# shellcheck source=tools/ci/docker_pull_retry.sh
source "$(dirname "${BASH_SOURCE[0]}")/docker_pull_retry.sh"

PREFIX="${CI_NET_PREFIX:-ci-net-}"
MAX_AGE="${CI_NET_MAX_AGE_SECS:-7200}"
LEFT_PREFIX="keep-selftest-"
NET_BLOCK=10.215
NET_TRY=""   # third octets to try, in order; empty means all. Set by the self-test only.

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

# create_net <name> [docker network create options]: the first free /24 of the
# block, from a random start. The daemon refuses a range that is in use, so two
# jobs never get the same one. On failure the reason is on stdout.
create_net() {
  local name=$1 out i try=$NET_TRY start=$((RANDOM % 256))
  shift
  [ -n "$try" ] || for ((i = 0; i < 256; i++)); do try+=" $(((start + i) % 256))"; done
  for i in $try; do
    out=$(docker network create --subnet "${NET_BLOCK}.${i}.0/24" "$@" "$name" 2>&1) && return 0
    case "$out" in *[Pp]"ool overlaps"*) ;; *) echo "$out"; return 1 ;; esac
  done
  echo "no free /24 left in ${NET_BLOCK}.0.0/16"
  return 1
}

create() {
  local name=${1:?usage: docker-net.sh create <name>} out
  [ "${CI_NET_REAP:-1}" = 0 ] || reap_stale
  if out=$(create_net "$name"); then
    return 0
  fi
  if [ "${CI_NET_REUSE:-0}" = 1 ] && docker network inspect "$name" >/dev/null 2>&1; then
    echo "network ${name} already exists; reusing it"
    return 0
  fi
  echo "::error::docker network create ${name} failed: ${out}. If no range is free, leaked ci-net-* networks hold them all on this host (see 'docker network ls'); stale ones are reaped automatically after ${MAX_AGE}s."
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
  local left="${LEFT_PREFIX}1-old" leftbusy="${LEFT_PREFIX}2-old" nolabel="${LEFT_PREFIX}3-old"
  local second="${p}second" none="${p}none" taken out
  # Ages are judged against a pinned clock (the fresh network's creation time
  # plus one second), not the wall clock: on a loaded host the daemon can
  # take a minute to answer, which aged the fresh network past any
  # wall-clock margin. The old networks predate the fresh one by at least the
  # sleep below, so with MAX_AGE=10 both sides keep about ten seconds of slack.
  MAX_AGE=10
  cleanup() {
    # shellcheck disable=SC2086
    [ -n "${SELFTEST_CID:-}" ] && docker rm -f $SELFTEST_CID >/dev/null 2>&1
    docker network rm "${SELFTEST_NETS[@]}" >/dev/null 2>&1
    return 0
  }
  SELFTEST_NETS=("$old" "$busy" "$fresh" "$other" "$left" "$leftbusy" "$nolabel" "$second" "$none")
  trap cleanup EXIT
  create_net "$nolabel" || return 1
  for nw in "$old" "$busy" "$other" "$left" "$leftbusy"; do
    create_net "$nw" --label ci-net-selftest=1 || return 1
  done
  if [ -n "$img" ]; then
    docker_pull_retry "$img" || return 1
    SELFTEST_CID=$(docker run -d --network "$busy" "$img" sleep 120) || return 1
    SELFTEST_CID+=" $(docker run -d --network "$leftbusy" "$img" sleep 120)" || return 1
  fi
  # A range that is in use: the next one is taken, and without a next one the
  # create fails with the reason.
  subnet() { docker network inspect -f '{{(index .IPAM.Config 0).Subnet}}' "$1" 2>/dev/null; }
  taken=$(subnet "$old")
  case "$taken" in
    "${NET_BLOCK}".*.0/24) ;;
    *) echo "selftest FAIL: ${old} has range '${taken}', not a /24 of ${NET_BLOCK}.0.0/16"; return 1 ;;
  esac
  taken=${taken#"${NET_BLOCK}".}; taken=${taken%%.*}
  NET_TRY=$taken
  if out=$(create_net "$none" --label ci-net-selftest=1); then
    echo "selftest FAIL: a range in use was given out again"; fail=1
  elif [[ "$out" != "no free /24 left"* ]]; then
    echo "selftest FAIL: unclear message without a free range: ${out}"; fail=1
  fi
  NET_TRY="$taken $(seq -s ' ' 0 255)"
  out=$(create_net "$second" --label ci-net-selftest=1) || { echo "selftest FAIL: no other range taken: ${out}"; fail=1; }
  NET_TRY=""
  sleep 20
  create_net "$fresh" --label ci-net-selftest=1 || return 1
  local fts
  fts=$(docker network inspect -f '{{json .Created}}' "$fresh") || return 1
  fts=$(date -d "${fts//\"/}" +%s) || return 1
  reap_stale "$((fts + 1))"
  has() { docker network inspect "$1" >/dev/null 2>&1; }
  has "$old" && { echo "selftest FAIL: old empty network survived"; fail=1; }
  has "$fresh" || { echo "selftest FAIL: fresh network was reaped"; fail=1; }
  has "$other" || { echo "selftest FAIL: non-matching name was reaped"; fail=1; }
  has "$left" && { echo "selftest FAIL: leftover of an earlier self-test survived"; fail=1; }
  has "$nolabel" || { echo "selftest FAIL: leftover name without the label was reaped"; fail=1; }
  if [ -n "$img" ]; then
    has "$busy" || { echo "selftest FAIL: network with an endpoint was reaped"; fail=1; }
    has "$leftbusy" || { echo "selftest FAIL: leftover with an endpoint was reaped"; fail=1; }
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
