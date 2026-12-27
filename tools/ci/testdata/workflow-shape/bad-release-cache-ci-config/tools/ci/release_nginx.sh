#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that uses the ci config without turning its cache off, on purpose.
bazel build --config="${BAZEL_CI_CONFIG}" \
  --disk_cache=/cache -- //:module
