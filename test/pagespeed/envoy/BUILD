load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_test",
    "pagespeed_cc_test_library",
)
load(
    "@envoy//bazel:envoy_build_system.bzl",
    "envoy_cc_test",
    "envoy_cc_test_library",
)

licenses(["notice"])  # Apache 2

# Mock implementations for Envoy PageSpeed filter unit testing.
# Provides mocks for Envoy interfaces (StreamDecoderFilterCallbacks,
# StreamEncoderFilterCallbacks, Dispatcher) and PageSpeed interfaces
# (UrlAsyncFetcher) needed for testing http_filter.cc and
# envoy_html_rewriter.cc.
pagespeed_cc_test_library(
    name = "envoy_mocks",
    hdrs = ["mocks.h"],
    # Manual like the tests that use it: a //test/... wildcard must not pull
    # in Envoy's test mocks (and with them a large part of Envoy).
    tags = ["manual"],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/http:http",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http:http",
        "@envoy//source/common/buffer:buffer_lib",
        "@envoy//source/common/http:header_map_lib",
        "@envoy//test/mocks/event:event_mocks",
        "@envoy//test/mocks/http:http_mocks",
        "@envoy//test/mocks/stream_info:stream_info_mocks",
        "@googletest//:gtest",
    ],
)

# Common copts for PageSpeed Envoy tests to suppress warnings from existing code.
_PAGESPEED_TEST_COPTS = [
    "-Wno-unused-parameter",
    "-Wno-old-style-cast",
]

# Envoy tests are Linux-only (Envoy deps don't build on Windows).
# Tagged "manual" to exclude from //test/pagespeed/... wildcards on Windows.
envoy_cc_test(
    name = "envoy_vhost_config_test",
    srcs = ["envoy_vhost_config_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        "//pagespeed/envoy:http_filter_lib",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

envoy_cc_test(
    name = "envoy_html_rewriter_test",
    srcs = ["envoy_html_rewriter_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        "//pagespeed/envoy:http_filter_lib",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

envoy_cc_test(
    name = "envoy_server_context_test",
    srcs = ["envoy_server_context_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        "//pagespeed/envoy:http_filter_lib",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

envoy_cc_test(
    name = "envoy_process_context_test",
    srcs = ["envoy_process_context_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        "//pagespeed/envoy:http_filter_lib",
        "@envoy//source/common/thread_local:thread_local_lib",
        "@envoy//test/test_common:utility_lib",
    ],
)

envoy_cc_test(
    name = "http_filter_test",
    srcs = ["http_filter_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        ":envoy_mocks",
        "//pagespeed/envoy:http_filter_lib",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@envoy//source/common/network:address_lib",
        "@envoy//source/common/stats:isolated_store_lib",
        "@envoy//test/mocks/ssl:ssl_mocks",
    ],
)

# The circuit_breaker setting: read from the proto, and wrapping the fetcher
# the process context makes.
envoy_cc_test(
    name = "envoy_circuit_breaker_test",
    srcs = ["envoy_circuit_breaker_test.cc"],
    copts = _PAGESPEED_TEST_COPTS,
    tags = ["manual"],
    deps = [
        "//pagespeed/envoy:http_filter_lib",
        "//pagespeed/system:circuit_breaker",
    ],
)

# The WebBotAuth* options stay inert on Envoy: no filter source reads them or
# uses the Web Bot Auth service. The source pin of
# //test/pagespeed/system:webbotauth_options_inert_pin_test, built for the
# Envoy sources, which only the Envoy filter build can load. Text only.
pagespeed_cc_test(
    name = "webbotauth_options_inert_pin_test",
    srcs = ["//test/pagespeed/system:webbotauth_options_inert_pin_test.cc"],
    copts = ["-DWEBBOTAUTH_INERT_PIN_ENVOY"],
    data = ["//pagespeed/envoy:envoy_port_sources"],
    shard_count = 1,
    tags = ["manual"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)
