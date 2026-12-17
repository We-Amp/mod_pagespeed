# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

load("//bazel:pagespeed_test.bzl", "pagespeed_cc_test")

licenses(["notice"])  # Apache 2

# Hermetic and offline: the policy takes already-resolved address literals, so
# the test needs no resolver, network or file system.
pagespeed_cc_test(
    name = "ssrf_guard_test",
    size = "small",
    srcs = ["ssrf_guard_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/net:ssrf_guard",
    ],
)
