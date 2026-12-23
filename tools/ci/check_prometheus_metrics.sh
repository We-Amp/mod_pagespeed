#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Runs Prometheus' own lint, `promtool check metrics`, over answers of
# ?format=prometheus.
#
#   tools/ci/check_prometheus_metrics.sh [FILE...]
#
# Without a file it checks the golden of the unit test. A real answer: run the
# system test with PAGESPEED_METRICS_OUT=<file>, or save the page with curl.
# It does not say which statistics are missing: docs/operations-monitoring.md
# names those left out on purpose, such as client_directives_ignored.
# Uses promtool from the PATH, else from the Prometheus image with Docker.
set -euo pipefail
# shellcheck source=tools/ci/docker_pull_retry.sh
source "$(dirname "${BASH_SOURCE[0]}")/docker_pull_retry.sh"

IMAGE="${PROMETHEUS_IMAGE:-prom/prometheus:v3.17.0}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

lint() {
  if command -v promtool >/dev/null 2>&1; then
    promtool check metrics
  else
    docker_pull_retry "$IMAGE" || return 1
    docker run --rm -i --entrypoint promtool "$IMAGE" check metrics
  fi
}

if [ "$#" -eq 0 ]; then
  set -- "$ROOT/test/pagespeed/system/testdata/prometheus_metrics.golden"
fi
failed=0
for file in "$@"; do
  # promtool accepts empty input.
  if ! grep -q '^# TYPE pagespeed_module_' "$file"; then
    echo "$file: no metrics of the module in it" >&2
    failed=1
  elif lint <"$file"; then
    echo "$file: ok"
  else
    echo "$file: refused by promtool" >&2
    failed=1
  fi
done
exit "$failed"
