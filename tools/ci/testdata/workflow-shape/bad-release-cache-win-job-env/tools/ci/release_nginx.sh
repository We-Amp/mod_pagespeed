#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build for Windows that sets a disk cache outside the release root, on purpose.
Set-JobEnv 'WIN_CACHE_DIR' 'C:/cache'
