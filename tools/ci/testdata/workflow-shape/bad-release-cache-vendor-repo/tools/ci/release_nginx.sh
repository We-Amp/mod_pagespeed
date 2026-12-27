#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that vendors with a shared repository cache, on purpose.
bazel --output_base="$OUTPUT_BASE" vendor --repository_cache=/srv/repo //...
