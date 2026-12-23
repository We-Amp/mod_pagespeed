#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Runs ../csp_nonce_module_test.mjs in Chromium, Firefox and WebKit against
# nginx with a locally built module, in front of an application that makes a
# new Content-Security-Policy nonce for each response.
#
#   test/browser/csp_nonce/run_module_check.sh BUILD_DIR SERVER_IMAGE
#
# BUILD_DIR holds ngx_pagespeed_module.so, factory_worker and libpagespeed.so.
# SERVER_IMAGE is an image with the nginx the module was built for (the dev
# container's image). Needs docker and the packages of ../package.json. The
# containers carry a prefix unique to this run and are removed on exit.
set -u
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../../.." && pwd)"
# shellcheck source=tools/ci/docker_pull_retry.sh
source "$ROOT/tools/ci/docker_pull_retry.sh"
BUILD="$(cd "${1:?usage: run_module_check.sh BUILD_DIR SERVER_IMAGE}" && pwd)" || exit 2
SERVER_IMAGE=${2:?usage: run_module_check.sh BUILD_DIR SERVER_IMAGE}
PREFIX="csp-nonce-$$-${RANDOM}"
# Pinned by digest (Scorecard); the tag must match playwright in ../package.json.
BROWSER_IMAGE="mcr.microsoft.com/playwright:v1.58.2-noble@sha256:6446946a1d9fd62d9ae501312a2d76a43ee688542b21622056a372959b65d63d"
MODULES="${NODE_MODULES:-$ROOT/test/browser/node_modules}"
if [ ! -d "$MODULES/playwright" ]; then
  (cd "$ROOT/test/browser" && npm ci --no-fund --no-audit) || exit 2
fi
docker_pull_retry "$BROWSER_IMAGE" || exit 2

LOGS=$(mktemp -d) || exit 2
chmod 777 "$LOGS"
cleanup() {
  docker rm -f "$PREFIX-browser" "$PREFIX-server" >/dev/null 2>&1 || true
  rm -rf "$LOGS"
}
trap cleanup EXIT

docker run -d --init --name "$PREFIX-server" --entrypoint bash \
  -v "$BUILD:/build:ro" -v "$HERE:/harness:ro" -v "$LOGS:/logs" \
  "$SERVER_IMAGE" /harness/start-server.sh >/dev/null || exit 2
# The browsers share the server's network: the pages are on localhost there,
# and nginx reaches the application the test starts.
docker run --rm --init --ipc=host --name "$PREFIX-browser" \
  --network "container:$PREFIX-server" \
  -v "$ROOT/test/browser:/browser:ro" -v "$MODULES:/node_modules:ro" \
  -v "$LOGS:/logs:ro" -w /browser -e ACCESS_LOG=/logs/access.log \
  "$BROWSER_IMAGE" node csp_nonce_module_test.mjs
rc=$?
if [ "$rc" -ne 0 ]; then
  docker logs --tail 20 "$PREFIX-server"
  tail -n 40 "$LOGS/error.log" "$LOGS/access.log"
fi
exit "$rc"
