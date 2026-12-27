#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build for Windows with the shared output root spelled out, on purpose.
bazelisk "--output_user_root=C:/b" shutdown
