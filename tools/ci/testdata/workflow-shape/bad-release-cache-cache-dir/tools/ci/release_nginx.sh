#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that hands a shared directory to the build script, on purpose.
CACHE_DIR="/srv/cache" bash build.sh
