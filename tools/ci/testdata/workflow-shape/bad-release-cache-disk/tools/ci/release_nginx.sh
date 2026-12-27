#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build with a shared disk cache, on purpose.
bazel build --disk_cache=/srv/cache -- //:module
