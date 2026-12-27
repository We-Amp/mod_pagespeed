#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build where only the second command of a line turns the cache off, on purpose.
bazel build --config=ci -- //:a && bazel build --config=ci --remote_cache= --remote_upload_local_results=false -- //:b
