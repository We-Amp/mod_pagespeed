# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# ada - WHATWG URL Standard parser (Apache-2.0 OR MIT)
# https://github.com/ada-url/ada

load("@rules_cc//cc:defs.bzl", "cc_library")

# src/ada.cpp is the library's unity translation unit: it #includes the other
# src/*.cpp files, so those are inputs only, never compiled on their own.
# URLPattern is left out (ADA_INCLUDE_URL_PATTERN=0, in `defines` so every
# includer of ada.h sees the same setting); nothing here uses it.
cc_library(
    name = "ada",
    srcs = ["src/ada.cpp"],
    hdrs = ["include/ada.h"] + glob(["include/ada/*.h"]),
    defines = ["ADA_INCLUDE_URL_PATTERN=0"],
    includes = ["include"],
    textual_hdrs = glob(
        [
            "src/*.cpp",
            "src/*.h",
        ],
        exclude = ["src/ada.cpp"],
    ),
    visibility = ["//visibility:public"],
)
