#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Runs ../integrity_test.mjs in Chromium, Firefox and WebKit against a server
# with the module, without and with the optimizer, and again after a restart of
# the server.
#
#   test/browser/integrity/run_module_check.sh apache|nginx image [module.so]
#
# image: an Ubuntu 24.04 image with the server, the module package and the
# optimizer package, as test/system/shared_cache/Dockerfile.<server> builds.
# module.so replaces the package's library. Needs docker. Every container and
# the network carry a prefix unique to this run and are removed on exit.
set -u
# shellcheck source=tools/ci/docker_pull_retry.sh
source "$(dirname "${BASH_SOURCE[0]}")/../../../tools/ci/docker_pull_retry.sh"
SERVER=${1:-} IMAGE=${2:-} SO=${3:-}
case "$SERVER" in apache|nginx) ;; *) SERVER= ;; esac
if [ -z "$SERVER" ] || [ -z "$IMAGE" ]; then
  echo "usage: run_module_check.sh apache|nginx image [module.so]" >&2
  exit 2
fi
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BROWSER_DIR="$(dirname "$HERE")"
[ -z "$SO" ] || SO="$(cd "$(dirname "$SO")" && pwd)/$(basename "$SO")"
PREFIX="${INTEGRITY_PREFIX:-integrity-$$-${RANDOM}}"
NET="$PREFIX-net"
# Pinned by digest (Scorecard); the tag must match playwright in ../package.json.
BROWSER_IMAGE="mcr.microsoft.com/playwright:v1.58.2-noble@sha256:6446946a1d9fd62d9ae501312a2d76a43ee688542b21622056a372959b65d63d"
docker_pull_retry "$BROWSER_IMAGE" || exit 2

OUT=$(mktemp -d) || exit 2
cleanup() {
  docker rm -f "$PREFIX-w0" "$PREFIX-w1" >/dev/null 2>&1 || true
  docker network rm "$NET" >/dev/null 2>&1 || true
  rm -rf "$OUT"
}
trap cleanup EXIT
chmod 755 "$OUT"

browser() { # [docker options --] command...
  local options=()
  while [ "$1" != -- ]; do options+=("$1"); shift; done
  shift
  docker run --rm --init --ipc=host --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$BROWSER_DIR:/browser" -v "$OUT:/fixtures" -w /browser \
    ${options[@]+"${options[@]}"} "$BROWSER_IMAGE" "$@"
}
[ -d "$BROWSER_DIR/node_modules/playwright" ] ||
  browser -- npm ci --no-fund --no-audit || exit 2
browser -- node integrity/build_fixtures.mjs /fixtures || exit 2
CI_NET_REAP=0 bash "$BROWSER_DIR/../../tools/ci/docker-net.sh" create "$NET" || exit 2

wait_ready() { # alias
  browser --network "$NET" -- bash -c "for i in \$(seq 1 60); do
    curl -fsS -o /dev/null http://$1/none-control/css.css && exit 0; sleep 1; done; exit 1" ||
    { docker logs --tail 40 "$PREFIX-$1" >&2; exit 2; }
}
rc=0
for worker in 0 1; do
  name="w$worker"
  MODULE_ARGS=()
  [ -z "$SO" ] || MODULE_ARGS=(-e MODULE_SO=/module.so -v "$SO:/module.so:ro")
  # The caller built or pulled this image.
  docker run -d --name "$PREFIX-$name" --network "$NET" --network-alias "$name" \
    -e WORKER="$worker" ${MODULE_ARGS[@]+"${MODULE_ARGS[@]}"} \
    -v "$OUT:/fixtures:ro" -v "$HERE:/harness:ro" \
    --entrypoint bash "$IMAGE" /harness/start-server.sh "$SERVER" >/dev/null || exit 2
  for restarted in 0 1; do
    [ "$restarted" = 0 ] || docker restart "$PREFIX-$name" >/dev/null || exit 2
    wait_ready "$name"
    echo "=== $SERVER, optimizer=$worker, restarted=$restarted"
    browser --network "$NET" -e INTEGRITY_ORIGIN="http://$name" \
      -e INTEGRITY_FIXTURES=/fixtures -e INTEGRITY_AFTER_RESTART="$restarted" \
      -- node integrity_test.mjs || rc=1
  done
done
echo "RESULT server=$SERVER rc=$rc"
exit "$rc"
