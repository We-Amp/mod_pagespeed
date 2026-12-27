#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that leaves the uploads on, on purpose.
bazel build --config=ci --remote_cache= -- //:module
