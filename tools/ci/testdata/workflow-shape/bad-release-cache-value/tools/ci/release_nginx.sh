#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that gives --remote_cache a value, on purpose.
bazel build --config=vendored "--remote_cache=${CACHE}" -- //:module
