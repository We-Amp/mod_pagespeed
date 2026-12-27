#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Fixture: a release build that mounts a shared directory as its cache, on purpose.
docker run --rm -v "/srv/cache:/cache" image true
