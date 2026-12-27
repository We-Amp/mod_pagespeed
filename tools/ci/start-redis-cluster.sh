#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# start-redis-cluster.sh NAME NETWORK: start six Redis nodes in cluster mode
# for redis_cache_cluster_test, in one container NAME on the docker network
# NETWORK. Prints the two variables the tests read, as NAME=value lines for
# $GITHUB_ENV; everything else goes to stderr. The tests themselves join the
# nodes to one cluster. Exit 1 when a node does not answer.
#
# The tests connect to localhost, so their container must run with
# `--network container:NAME`. Docker refuses --add-host on such a container
# and gives it the hosts file of NAME, so the host mapping of the remote build
# cache is set here instead. Of the flags of remote_cache_docker_args only that
# one: the nodes never get the mount with the cache credentials.
#
# The caller removes the container, by name.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=tools/ci/docker_pull_retry.sh
source "${HERE}/docker_pull_retry.sh"
# shellcheck source=tools/ci/remote-cache-docker-args.sh
source "${HERE}/remote-cache-docker-args.sh"

NAME="${1:?usage: start-redis-cluster.sh NAME NETWORK}"
NETWORK="${2:?usage: start-redis-cluster.sh NAME NETWORK}"
PORTS="7001 7002 7003 7004 7005 7006"

CACHE_ARGS=()
remote_cache_docker_args CACHE_ARGS
HOST_ARGS=()
for flag in ${CACHE_ARGS[@]+"${CACHE_ARGS[@]}"}; do
  case "${flag}" in --add-host=*) HOST_ARGS+=("${flag}") ;; esac
done

docker_pull_retry redis:7-alpine
docker rm -f "${NAME}" >/dev/null 2>&1 || true
# shellcheck disable=SC2016,SC2086  # expands in the container; one word per port
docker run -d --init --name "${NAME}" --network "${NETWORK}" ${HOST_ARGS[@]+"${HOST_ARGS[@]}"} \
  --memory 768m --tmpfs /data redis:7-alpine sh -c '
    for port in "$@"; do
      mkdir "/data/${port}"
      redis-server --port "${port}" --dir "/data/${port}" --cluster-enabled yes \
        --cluster-node-timeout 1000 --cluster-replica-no-failover yes \
        --save "" --maxmemory 64mb &
    done
    wait' sh ${PORTS} >&2

IDS=""
for port in ${PORTS}; do
  id=""
  for _ in $(seq 1 30); do
    id="$(docker exec "${NAME}" redis-cli -p "${port}" cluster myid 2>/dev/null)" || id=""
    [[ "${id}" =~ ^[0-9a-f]{40}$ ]] && break
    id=""
    sleep 1
  done
  if [ -z "${id}" ]; then
    echo "::error::the Redis cluster node on port ${port} never became ready" >&2
    docker logs --tail 30 "${NAME}" >&2 || true
    exit 1
  fi
  IDS="${IDS:+${IDS} }${id}"
done
echo "REDIS_CLUSTER_PORTS=${PORTS}"
echo "REDIS_CLUSTER_IDS=${IDS}"
