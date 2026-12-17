# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Outbound address policy: the canonical copy of the dependency-free address
# classifier (private, loopback, link-local, metadata and reserved ranges; URL
# and host-literal checks). Other projects vendor these files byte for byte;
# keep edits here and never hand-edit a vendored copy.

load("@rules_cc//cc:defs.bzl", "cc_library")

licenses(["notice"])  # Apache 2

cc_library(
    name = "ssrf_guard",
    srcs = ["ssrf_guard.cc"],
    hdrs = ["ssrf_guard.h"],
    visibility = ["//visibility:public"],
)
