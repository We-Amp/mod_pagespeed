#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that turns the cache off before the config that names it, on purpose.
bazel build --remote_cache= --remote_upload_local_results=false \
  --config=ci -- //:module
