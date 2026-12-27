#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a Windows release build in the shared disk cache, on purpose.
"--disk_cache=$env:CI_WIN_CACHE_DIR"
