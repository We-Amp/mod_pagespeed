#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a Windows release build in the shared output root, on purpose.
"--output_user_root=$env:CI_WIN_BAZEL_OUTPUT_ROOT"
