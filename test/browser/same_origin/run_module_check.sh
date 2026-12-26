#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Runs ../same_origin_module_test.mjs in Chromium, Firefox and WebKit against
# a server with the module and the optimizer, over HTTPS.
#
#   test/browser/same_origin/run_module_check.sh apache|nginx image [module.so]
#
# image: an Ubuntu 24.04 image with the server, the module package and the
# optimizer package, as test/system/shared_cache/Dockerfile.<server> builds.
# module.so replaces the package's library. Needs docker. Both containers carry
# a prefix unique to this run and are removed on exit.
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
PREFIX="${SAME_ORIGIN_PREFIX:-same-origin-$$-${RANDOM}}"
# Pinned by digest (Scorecard); the tag must match playwright in ../package.json.
BROWSER_IMAGE="mcr.microsoft.com/playwright:v1.58.2-noble@sha256:6446946a1d9fd62d9ae501312a2d76a43ee688542b21622056a372959b65d63d"
docker_pull_retry "$BROWSER_IMAGE" || exit 2

TLS=$(mktemp -d) || exit 2
cleanup() {
  docker rm -f "$PREFIX-browser" "$PREFIX-server" >/dev/null 2>&1 || true
  rm -rf "$TLS"
}
trap cleanup EXIT
chmod 755 "$TLS"

if [ ! -d "$BROWSER_DIR/node_modules/playwright" ]; then
  docker run --rm --init --user "$(id -u):$(id -g)" -e HOME=/tmp \
    -v "$BROWSER_DIR:/browser" -w /browser "$BROWSER_IMAGE" \
    npm ci --no-fund --no-audit || exit 2
fi
# A key for this run only.
docker run --rm --user "$(id -u):$(id -g)" -v "$TLS:/tls" --entrypoint openssl \
  "$IMAGE" req -x509 -newkey rsa:2048 -nodes -days 2 -subj /CN=example.test \
  -addext subjectAltName=DNS:www.example.test,DNS:shop.example.test \
  -keyout /tls/key.pem -out /tls/cert.pem 2>/dev/null || exit 2
chmod 644 "$TLS/key.pem"

MODULE_ARGS=()
if [ -n "$SO" ]; then
  SO="$(cd "$(dirname "$SO")" && pwd)/$(basename "$SO")"
  MODULE_ARGS=(-e MODULE_SO=/module.so -v "$SO:/module.so:ro")
fi
# The caller built or pulled this image.
docker run -d --init --name "$PREFIX-server" \
  --add-host www.example.test:127.0.0.1 --add-host shop.example.test:127.0.0.1 \
  ${MODULE_ARGS[@]+"${MODULE_ARGS[@]}"} \
  -v "$HERE:/harness:ro" -v "$TLS:/tls:ro" \
  --entrypoint bash "$IMAGE" /harness/start-server.sh "$SERVER" >/dev/null || exit 2
# The browsers share the server's network and its hosts file, and the server
# reaches the application the test starts.
docker run --rm --init --ipc=host --name "$PREFIX-browser" \
  --network "container:$PREFIX-server" \
  -v "$BROWSER_DIR:/browser:ro" -v "$TLS:/tls:ro" -w /browser \
  "$BROWSER_IMAGE" node same_origin_module_test.mjs
rc=$?
[ "$rc" -eq 0 ] || docker logs --tail 40 "$PREFIX-server"
echo "RESULT server=$SERVER rc=$rc"
exit "$rc"
