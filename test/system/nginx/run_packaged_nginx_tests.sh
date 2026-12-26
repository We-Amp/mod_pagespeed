#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# The nginx tests that run_nginx_tests.sh always skips, in a container with
# Ubuntu 24.04's own nginx:
#
#   test/system/nginx/run_packaged_nginx_tests.sh path/to/ngx_pagespeed_module.so
#
# - a start as root, with workers that run as another user;
# - a response compressed by the distribution's Brotli module for nginx
#   (package libnginx-mod-http-brotli-filter);
# - stored gzip copies and client addresses behind a proxy: the test image's
#   nginx has no gzip_static and no realip module, this one has both.
#
# The module must be built for that nginx (1.24.0). A skipped case fails the
# run. Needs docker and the distribution's package archive; the container is
# removed at the end. PACKAGED_NGINX_CONTAINER names it.
set -euo pipefail

SO="${1:?usage: run_packaged_nginx_tests.sh <ngx_pagespeed_module.so>}"
# docker would make a folder of a path that does not exist.
[ -f "${SO}" ] || { echo "no such file: ${SO}" >&2; exit 2; }
SO="$(realpath "${SO}")"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
# The image the shared-cache check pins.
IMAGE="$(sed -n 's/^FROM //p' "${ROOT}/test/system/shared_cache/Dockerfile.nginx")"

docker run --rm --init --cpus=2 --memory=4g --memory-swap=4g \
  --name "${PACKAGED_NGINX_CONTAINER:-packaged-nginx-tests-$$}" \
  -e DEBIAN_FRONTEND=noninteractive -e UBUNTU_MIRROR \
  -v "${ROOT}:/src:ro" \
  -v "${SO}:/module/ngx_pagespeed_module.so:ro" \
  "${IMAGE}" bash -c '
    set -euo pipefail
    bash /src/tools/ci/apt-robust.sh update
    bash /src/tools/ci/apt-robust.sh install \
      nginx libnginx-mod-http-brotli-filter \
      python3-pytest python3-pytest-timeout python3-requests
    echo "load_module /module/ngx_pagespeed_module.so;" > /tmp/nginx.conf
    export PAGESPEED_SERVER_TYPE=nginx
    export PAGESPEED_NGINX_BINARY=/usr/sbin/nginx
    export PAGESPEED_NGINX_CONFIG_FILE=/tmp/nginx.conf
    # An empty list: no case may skip.
    export PAGESPEED_SKIP_COUNTS=/dev/null
    cd /src/test/system
    python3 -B -m pytest -p no:cacheprovider \
      -p pagespeed_test_framework.skip_counts \
      nginx/test_nginx_root_start_cache_owner.py \
      nginx/test_nginx_gzip_types.py::TestGzipTypes::test_brotli_copy_has_the_same_vary \
      nginx/test_nginx_gzip_types.py::TestGzipTypes::test_stored_gzip_copy_has_the_same_vary \
      system/test_self_fetch_access.py::TestSelfFetchMarkerBehindRealip \
      system/test_self_fetch_access.py::TestSelfFetchThroughASameHostFront \
      system/test_admin_rearm_local.py::TestRearmOnAPublicAdmin::test_remote_peer_named_loopback_by_a_header_is_refused
  '
