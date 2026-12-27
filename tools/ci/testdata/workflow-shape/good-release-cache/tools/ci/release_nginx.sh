#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: release builds with the shared cache turned off.
# A comment may name it: BAZEL_CACHE_HOST, --remote_cache=http://cache.invalid.
bazel --output_user_root=/tmp/bazel-out \
  build --config="${BAZEL_CI_CONFIG}" --config=hardening \
  --remote_cache= --remote_upload_local_results=false --disk_cache=/cache \
  -- //:module
flags=(--config=ci --remote_cache= --remote_upload_local_results=false)
bazel build --config=vendored --config=clang-libstdcxx13 -- //:module "${flags[@]}"
CACHE_ROOT="${HOME}/.cache/mps-release-own"
docker run --rm -v "${CACHE_ROOT}:/cache" image true
OUTPUT_BASE="$(mktemp -d "${RUNNER_TEMP}/release-vendor.XXXXXX")"
REPO_CACHE="${RUNNER_TEMP}/release-bazel-repo"
bazel --output_base="$OUTPUT_BASE" vendor --vendor_dir=vendor "--repository_cache=${REPO_CACHE}" //...
bazelisk "--output_user_root=$outRoot" shutdown
