#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that names the cache host variable, on purpose.
docker run --rm --add-host="cache:${BAZEL_CACHE_HOST}" image true
