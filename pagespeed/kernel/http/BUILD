load("@bazel_skylib//rules:common_settings.bzl", "string_flag")
load("@protobuf//bazel:cc_proto_library.bzl", "cc_proto_library")
load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library")
load("@rules_proto//proto:defs.bzl", "proto_library")
load(":url_backend.bzl", "URL_BACKEND_NO_MATCH")

licenses(["notice"])  # Apache 2

genrule(
    name = "bot_checker_cc_gperf",
    srcs = ["bot_checker.gperf"],
    outs = ["bot_checker.gp.cc"],
    cmd = ("gperf -m10 $< > $@"),
)

proto_library(
    name = "http_proto",
    srcs = [
        "http.proto",
        "image_types.proto",
    ],
    visibility = ["//visibility:public"],
)

cc_proto_library(
    name = "http_proto_cc",
    deps = [":http_proto"],
)

cc_library(
    name = "http",
    srcs = [
        "caching_headers.cc",
        "client_directives.cc",
        "content_type.cc",
        "data_url.cc",
        "domain_registry.cc",
        "headers.cc",
        "http_names.cc",
        "http_options.cc",
        "request_headers.cc",
        "response_headers.cc",
        "response_headers_parser.cc",
        "semantic_type.cc",
        "user_agent_matcher.cc",
        "user_agent_normalizer.cc",
        ":bot_checker_cc_gperf",
    ],
    hdrs = [
        "bot_checker.h",
        "caching_headers.h",
        "client_directives.h",
        "content_type.h",
        "data_url.h",
        "domain_registry.h",
        "headers.h",
        "http_names.h",
        "http_options.h",
        "request_headers.h",
        "response_headers.h",
        "response_headers_parser.h",
        "semantic_type.h",
        "user_agent_matcher.h",
        "user_agent_normalizer.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":google_url",
        ":http_proto_cc",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/util:util_re2",
        "@libpsl//:libpsl",
    ],
)

# Whether a response about to be stored as plain is compressed.
cc_library(
    name = "compressed_body",
    srcs = ["compressed_body.cc"],
    hdrs = ["compressed_body.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":http",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/packs:entity_decode",
    ],
)

# GoogleUrl and the URL parser behind it.  The parser is chosen at build
# time: --//pagespeed/kernel/http:url_backend=ada (the WHATWG URL Standard
# parser, the default) or =gurl (googleurl, the previous default).  A build
# links only the backend it selects; tests, benchmarks and fuzzers may link
# both backend libraries and switch between them (google_url_backend.h).
string_flag(
    name = "url_backend",
    build_setting_default = "ada",
    values = [
        "ada",
        "gurl",
    ],
    visibility = ["//visibility:public"],
)

config_setting(
    name = "url_backend_gurl",
    flag_values = {":url_backend": "gurl"},
    visibility = ["//visibility:public"],
)

config_setting(
    name = "url_backend_ada",
    flag_values = {":url_backend": "ada"},
    visibility = ["//visibility:public"],
)

cc_library(
    name = "google_url",
    srcs = [
        "google_url.cc",
        "query_params.cc",
    ],
    hdrs = [
        "google_url.h",
        "query_params.h",
    ],
    local_defines = select(
        {
            ":url_backend_ada": ["PAGESPEED_URL_BACKEND_ADA"],
            ":url_backend_gurl": [],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
    visibility = ["//visibility:public"],
    deps = [
        ":google_url_backend",
        "//pagespeed/kernel/base:pagespeed_base",
        "@com_google_absl//absl/strings",
    ] + select(
        {
            ":url_backend_ada": [":google_url_ada"],
            ":url_backend_gurl": [":google_url_gurl"],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
)

cc_library(
    name = "google_url_backend",
    hdrs = ["google_url_backend.h"],
    visibility = [
        "//benchmark/pagespeed/kernel/http:__pkg__",
        "//pagespeed/kernel/http:__pkg__",
        "//test/pagespeed/kernel/http:__pkg__",
    ],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

cc_library(
    name = "google_url_gurl",
    srcs = ["google_url_gurl.cc"],
    visibility = [
        "//benchmark/pagespeed/kernel/http:__pkg__",
        "//pagespeed/kernel/http:__pkg__",
        "//test/pagespeed/kernel/http:__pkg__",
    ],
    deps = [
        ":google_url_backend",
        "//pagespeed/kernel/base:pagespeed_base",
        "@com_googlesource_googleurl//url",
    ],
)

cc_library(
    name = "google_url_ada",
    srcs = ["google_url_ada.cc"],
    visibility = [
        "//benchmark/pagespeed/kernel/http:__pkg__",
        "//pagespeed/kernel/http:__pkg__",
        "//test/pagespeed/kernel/http:__pkg__",
    ],
    deps = [
        ":google_url_backend",
        "//pagespeed/kernel/base:pagespeed_base",
        "@ada",
    ],
)

# Upper bounds on a fetched response, shared by the curl fetcher and the
# native nginx fetcher. Header-only and dependency-free so the standalone
# native-fetcher body test can use it.
cc_library(
    name = "fetch_limits",
    hdrs = ["fetch_limits.h"],
    visibility = ["//visibility:public"],
)

# The known difference classes between the two URL parsers, decided from
# the input text (tools/url-corpus/generate.py's rule, in C++).  Tests and
# fuzzers only.
cc_library(
    name = "url_difference_class",
    srcs = ["url_difference_class.cc"],
    hdrs = ["url_difference_class.h"],
    visibility = [
        "//pagespeed/kernel/http:__pkg__",
        "//test/pagespeed/kernel/http:__pkg__",
    ],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# Fuzz harness for GoogleUrl on the ada parser (google_url_fuzz.cc): the
# default build is a deterministic replay; -DGOOGLE_URL_LIBFUZZER exposes
# LLVMFuzzerTestOneInput for -fsanitize=fuzzer, and
# -DGOOGLE_URL_FUZZ_DIFFERENTIAL adds the comparison with googleurl.
#   bazel run --config=clang-asan -c opt \
#       //pagespeed/kernel/http:google_url_fuzz -- FILES...
cc_binary(
    name = "google_url_fuzz",
    srcs = ["google_url_fuzz.cc"],
    tags = ["manual"],
    deps = [
        ":google_url",
        ":google_url_ada",
        ":google_url_backend",
        ":google_url_gurl",
        ":url_difference_class",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The host of a configured domain or pattern in the ASCII form ada reports
# (configured_host_ada.h); ada builds only.
cc_library(
    name = "configured_host_ada",
    srcs = ["configured_host_ada.cc"],
    hdrs = ["configured_host_ada.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@ada",
    ],
)

# The spellings of a URL that operator patterns are matched against
# (url_spellings.h): one with googleurl, a second for the few forms the ada
# parser writes differently.
cc_library(
    name = "url_spellings",
    srcs = select(
        {
            ":url_backend_ada": ["url_spellings_ada.cc"],
            ":url_backend_gurl": ["url_spellings_gurl.cc"],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
    hdrs = ["url_spellings.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@com_google_absl//absl/functional:function_ref",
    ] + select(
        {
            ":url_backend_ada": [
                ":configured_host_ada",
                "@ada",
            ],
            ":url_backend_gurl": [],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
)

# The known AI agent table (a build-time snapshot, known_agent_table.inc,
# written by tools/gen_known_agent_table.py) and its User-Agent matcher.
cc_library(
    name = "known_agent_table",
    srcs = ["known_agent_table.cc"],
    hdrs = ["known_agent_table.h"],
    textual_hdrs = ["known_agent_table.inc"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)
