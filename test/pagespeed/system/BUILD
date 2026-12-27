load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_test")
load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_test",
    "pagespeed_cc_test_library",
)

licenses(["notice"])  # Apache 2

# The recording ABI wrapper, for a port's tests that read what its engine
# hands to the library.
exports_files(
    ["recording_daemon_abi.h"],
    visibility = [
        "//test/pagespeed/apache:__pkg__",
        "//test/pagespeed/iis:__pkg__",
    ],
)

# Built again with the Envoy sources (test/pagespeed/envoy), which only the
# Envoy filter build can load.
exports_files(
    ["webbotauth_options_inert_pin_test.cc"],
    visibility = ["//test/pagespeed/envoy:__pkg__"],
)

# The live runner's tests compare its key sets with this schema check's.
exports_files(
    ["daemon_html_conformance_cases_test.cc"],
    visibility = ["//test/system/pagespeed_test_framework:__pkg__"],
)

cc_binary(
    name = "redis_cache_cluster_setup",
    testonly = True,
    srcs = [
        "redis_cache_cluster_setup_main.cc",
    ],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/system:test_base",
    ],
)

# APR-free test base for system tests that don't need APR TCP helpers.
# Use this for tests that only need pagespeed/system and kernel test utilities.
pagespeed_cc_test_library(
    name = "test_base_core",
    deps = [
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/cache:cache_test_base",
        "//test/pagespeed/kernel/thread:thread_test_base",
    ] + select({
        "@platforms//os:windows": ["//pagespeed/system:system_windows"],
        "//conditions:default": ["//pagespeed/system"],
    }),
)

# Full test base with APR TCP helpers for Redis/Memcached cluster tests.
# Depends on APR for socket operations (Linux-only).
pagespeed_cc_test_library(
    name = "test_base",
    srcs = [
        "redis_cache_cluster_setup.cc",
        "tcp_connection_for_testing.cc",
        "tcp_server_thread_for_testing.cc",
    ],
    hdrs = [
        "redis_cache_cluster_setup.h",
        "tcp_connection_for_testing.h",
        "tcp_server_thread_for_testing.h",
    ],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/system:test_base_core",
        "//pagespeed/apache:apache_apr",
    ],
)

# POSIX TCP server helper - uses POSIX sockets (Linux-only).
pagespeed_cc_test_library(
    name = "posix_tcp_server_for_testing",
    srcs = [
        "tcp_server_thread_for_testing_posix.cc",
    ],
    hdrs = [
        "tcp_server_thread_for_testing_posix.h",
    ],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Hermetic in-process HTTP/HTTPS test server + embedded test certificates.
# Replaces the curl fetcher test's former dependency on public-internet hosts
# (httpbin.org, badssl.com, www.google.com). HTTPS uses BoringSSL server-side,
# the same TLS library libcurl links against in this build. Linux-only (POSIX
# sockets + BoringSSL, matching the test target).
pagespeed_cc_test_library(
    name = "curl_test_server",
    srcs = [
        "curl_test_server.cc",
    ],
    hdrs = [
        "curl_test_certs.h",
        "curl_test_server.h",
    ],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/util",
        "@boringssl//:ssl",
    ],
)

# Hermetic: serves all endpoints from an in-process server on 127.0.0.1 over
# ephemeral ports, so it passes with the public internet unreachable. No
# "external"/"requires-network" tags -- it is part of the default test run and
# the release gate.
# Key-directory fetches on the server side: the startup check of the fetch
# settings and the dedicated curl transport, against the local test server.
pagespeed_cc_test(
    name = "key_directory_fetch_test",
    srcs = ["key_directory_fetch_test.cc"],
    shard_count = 1,
    size = "medium",
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/http",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/util",
        "//pagespeed/kernel/webbotauth:webbotauth_netfetch",
        "//pagespeed/system:key_directory_fetch",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:curl_test_server",
    ],
)

pagespeed_cc_test(
    name = "curl_url_async_fetcher_test",
    srcs = [
        "curl_url_async_fetcher_test.cc",
    ],
    shard_count = 1,
    size = "large",
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/http",
        "//pagespeed/system:curl_fetcher",
        "//pagespeed/system:system_ca_file",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/util",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:curl_test_server",
        "//test/pagespeed/system:posix_tcp_server_for_testing",
    ],
)

# The curl fetcher connects to the host and port GoogleUrl reports, on the
# URL parser the build uses, for every row of the shared URL corpus.
pagespeed_cc_test(
    name = "curl_host_agreement_test",
    srcs = ["curl_host_agreement_test.cc"],
    data = ["//test/pagespeed/kernel/http:url_corpus"],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//bazel:curl",
        "//pagespeed/kernel/http",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# UDS daemon-reader tests - hermetic (in-process unix-socket server).
pagespeed_cc_test(
    name = "daemon_reader_test",
    srcs = [
        "daemon_reader_test.cc",
    ],
    shard_count = 1,
    size = "large",
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/system:curl_fetcher",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/util",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# =============================================================================
# Fine-grained test targets for faster test iteration
# =============================================================================

# External server spec tests - no external server required
pagespeed_cc_test(
    name = "external_server_spec_test",
    srcs = ["external_server_spec_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/system:external_server_spec",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# AddHeadersFetcher unit test - pure unit test, no external server required.
# The file was present in the tree but built by no target; wire it so its
# cases actually run as part of the default test pass.
pagespeed_cc_test(
    name = "add_headers_fetcher_test",
    srcs = ["add_headers_fetcher_test.cc"],
    shard_count = 1,
    deps = [
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/system:test_base_core",
    ],
)

# The circuit-breaker fetcher wrapper: what it passes through to the fetcher
# it wraps (shutdown, timeout, HTTPS support), and its open/half-open/closed
# cycle.
pagespeed_cc_test(
    name = "circuit_breaker_fetcher_test",
    srcs = ["circuit_breaker_fetcher_test.cc"],
    shard_count = 1,
    deps = [
        "//net/instaweb/http",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/opt/http",
        "//pagespeed/system:circuit_breaker",
        "//pagespeed/system:circuit_breaker_fetcher",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# Redis cache tests only - requires Redis server
pagespeed_cc_test(
    name = "redis_cache_test",
    srcs = ["redis_cache_cluster_test.cc"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/system:test_base",
    ],
)

# Memcached cache tests only - requires Memcached server.
# Uses memcached_cache.h and posix_timer.h (POSIX-only).
pagespeed_cc_test(
    name = "memcached_cache_test",
    srcs = ["memcached_cache_test.cc"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/system:test_base",
    ],
)

# Single-server RedisCache tests (distinct from the wired cluster test, which
# builds redis_cache_cluster_test.cc).  This file was present but built by no
# target.  Like the cluster test it depends on test_base (TCP helpers + APR)
# and self-skips via PrepareRedisOrSkip() when $REDIS_PORT is unset, so it is
# safe in the default run -- start a server (install/run_program_with_redis.sh)
# and set $REDIS_PORT to actually exercise it.
pagespeed_cc_test(
    name = "redis_cache_single_server_test",
    srcs = ["redis_cache_test.cc"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/system:test_base",
    ],
)

# System core tests - tests that don't require Redis/Memcached
pagespeed_cc_test(
    name = "system_core_test",
    srcs = [
        "in_place_resource_recorder_test.cc",
        "system_message_handler_test.cc",
    ],
    shard_count = 1,
    deps = [
        "//test/pagespeed/system:test_base_core",
    ],
)

# How server contexts pick up a touch of cache.flush (no Redis/Memcached).
pagespeed_cc_test(
    name = "system_server_context_test",
    srcs = ["system_server_context_test.cc"],
    shard_count = 1,
    deps = [
        "//test/pagespeed/system:test_base_core",
    ],
)

# Loopback route fetcher test - uses POSIX sockets (Linux-only).
pagespeed_cc_test(
    name = "loopback_route_fetcher_test",
    srcs = ["loopback_route_fetcher_test.cc"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/pagespeed/kernel/http:url_backend_testing",
        "//test/pagespeed/system:test_base_core",
    ],
)

# System caches integration test - requires both Redis and Memcached.
# Uses mkdtemp and /tmp paths (POSIX-only).
pagespeed_cc_test(
    name = "system_caches_test",
    srcs = ["system_caches_test.cc"],
    # Sharded so one slow case cannot eat the whole 900 s large-test budget
    # (issue #260). Shards run as concurrent processes that all talk to the
    # job's one memcached and one redis server; that is safe only because the
    # keys this binary sends those servers carry a per-process prefix
    # (issue #204).
    shard_count = 6,
    size = "large",
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/system:site_cache_fragment",
        "//test/pagespeed/system:test_base_core",
    ],
)

# Admin site tests - no external server required.
pagespeed_cc_test(
    name = "admin_site_test",
    srcs = ["admin_site_test.cc"],
    # The message-template fixture shared with the admin console's tests.
    data = ["testdata/message_templates.tsv"],
    shard_count = 1,
    deps = [
        "//test/pagespeed/system:test_base_core",
    ],
)

# The Prometheus text format: the documented list of metrics as a golden, the
# buckets, and that every statistic the table reads is registered.
pagespeed_cc_test(
    name = "prometheus_metrics_test",
    srcs = ["prometheus_metrics_test.cc"],
    data = ["testdata/prometheus_metrics.golden"],
    shard_count = 1,
    deps = [
        "//pagespeed/system:prometheus_metrics",
        "//test/pagespeed/system:test_base_core",
    ],
)

# A real, dlopen-able stand-in for the daemon's client library.
#
# The stub daemon library's runfiles file name, in ONE place (the header is
# the one place that fact lives).
cc_library(
    name = "daemon_stub_test_util",
    testonly = True,
    hdrs = ["daemon_stub_test_util.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//test/pagespeed/kernel/base:pagespeed_gtest",
    ],
)

# The binding test against the SHIPPED optimizer client library, on Windows
# only and manual on purpose: the artefact's path comes only from the
# PAGESPEED_DAEMON_LIBRARY_UNDER_TEST environment variable, and the case
# skips with a plain reason when it is unset or names no file, so it belongs
# to no default CI label.
pagespeed_cc_test(
    name = "daemon_shipped_binding_test",
    srcs = ["daemon_shipped_binding_test.cc"],
    shard_count = 1,
    tags = ["manual"],
    target_compatible_with = ["@platforms//os:windows"],
    deps = [
        "//pagespeed/system:daemon_adapter",
    ],
)

# LoadDaemonAbi is the one part of the adapter no injected fake can reach --
# every other test replaces the loader wholesale -- so its symbol binding,
# version gate and layout handshake had never executed. Three flavours, because
# a symbol cannot be un-exported at run time and each absence is a different
# answer from the loader: the sized initializer is OPTIONAL (an older daemon
# that lacks it must still load), and the Vary-Accept predicate is REQUIRED (a
# library that lacks it is refused, whatever version it claims).  Built as a
# POSIX shared object and as a Windows DLL (exports from the .def).
cc_binary(
    name = "libdaemon_stub.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    # No C++ runtime: this object is dlopen()ed and dlclose()d once per test,
    # and a statically linked runtime allocates its one-time state on every
    # load without returning it on unload. See daemon_stub_lib.cc.
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_lib.def",
)

cc_binary(
    name = "libdaemon_stub_unsized.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_OMIT_SIZED_INIT"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_unsized.def",
)

# A library that REPORTS the floor version but does not export the entry point
# that version publishes. It is the only thing that can tell a required binding
# from an optional one: against a truthful library both behave identically, so
# without this flavour "the Vary-Accept predicate is in the floor" would be a
# claim in a comment rather than a property under test.
cc_binary(
    name = "libdaemon_stub_no_varies_accept.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_OMIT_VARIES_ACCEPT"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_no_varies_accept.def",
)

# The pre-H1 daemon: no cache_dir_generation reader. Like the sized
# initializer this entry point is bound OPTIONALLY, so this flavour is what
# proves its absence still loads -- the adapter's legacy-layout tolerance is a
# claim in a comment until a library that genuinely lacks the symbol loads.
# The flavour also lacks ps_serve_stats_record_hit_host (the later host-aware
# serve recorder, equally optional), so it stands for "an older optimizer"
# for both entry points; a module that bound either as required would fail to
# load it, which is what the serve-arm test relies on.
cc_binary(
    name = "libdaemon_stub_no_generation.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_OMIT_GENERATION"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_no_generation.def",
)

# A library that publishes the HTML cache policy. The default stub does not,
# which is what stands for a library without it.
cc_binary(
    name = "libdaemon_stub_html_policy.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_HTML_POLICY"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_policy.def",
)

# A library that publishes the HTML serve set (C API 1.13 + 1.14) beside the
# store policy. A library reporting less than 1.14 is refused at load, so a
# case that sets a lower PS_STUB_MINOR stands for a refused peer.
cc_binary(
    name = "libdaemon_stub_html_serve.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve.def",
)

# The HTML serve set less ps_cache_read_site_purge_epoch, while reporting 1.14.
# The three purge-time calls are bound with the floor, so the loader refuses
# this library, naming the call it lacks.
cc_binary(
    name = "libdaemon_stub_html_serve_partial.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_OMIT_SITE_PURGE_EPOCH_READ",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_partial.def",
)

# The HTML serve set and the C API 1.15 set (serving cached HTML, the request
# policy). The 1.15 set is bound only when the reported minor is 15 or later,
# so the same library stands for a 1.14 and a 1.15 peer.
cc_binary(
    name = "libdaemon_stub_html_serve_15.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_HTML_SERVE_15",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_15.def",
)

# The 1.15 set less ps_html_unsafe_method_invalidates (the last symbol the
# binding resolves), while reporting 1.15: the 1.14 set is bound and none of
# the 1.15 one is.
cc_binary(
    name = "libdaemon_stub_html_serve_15_partial.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_HTML_SERVE_15",
        "PS_STUB_OMIT_UNSAFE_METHOD_INVALIDATES",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_15_partial.def",
)

# The 1.15 set and the C API 1.16 set (compressed Markdown copies). The 1.16
# set is bound only when the reported minor is 16 or later.
cc_binary(
    name = "libdaemon_stub_html_serve_16.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_HTML_SERVE_15",
        "PS_STUB_HTML_SERVE_16",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_16.def",
)

# The 1.16 set and the C API 1.17 set (the worker's statement that it derives
# Markdown copies of module-stored pages). The 1.17 set is bound only when the
# reported minor is 17 or later.
cc_binary(
    name = "libdaemon_stub_html_serve_17.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_HTML_SERVE_15",
        "PS_STUB_HTML_SERVE_16",
        "PS_STUB_HTML_SERVE_17",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_17.def",
)

# The 1.16 set less ps_markdown_select_encoding (the last symbol the binding
# resolves), while reporting 1.16: the 1.15 set is bound and none of the 1.16
# one is.
cc_binary(
    name = "libdaemon_stub_html_serve_16_partial.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = [
        "PS_STUB_HTML_POLICY",
        "PS_STUB_HTML_SERVE",
        "PS_STUB_HTML_SERVE_15",
        "PS_STUB_HTML_SERVE_16",
        "PS_STUB_OMIT_MARKDOWN_SELECT_ENCODING",
    ],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_html_serve_16_partial.def",
)

# A daemon package from before the per-failure explanation was published. Like
# the two flavours above this entry point is bound OPTIONALLY, so this library
# must still load and still work; without it "an older library is unaffected"
# would be a claim in a comment.
cc_binary(
    name = "libdaemon_stub_no_last_error.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_OMIT_LAST_ERROR"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_no_last_error.def",
)

# A library that REPORTS the floor but does not export the three _site cache
# entry points. They are bound unconditionally, so the loader refuses it;
# without this flavour "a library without the sited calls is refused" would be
# a comment. (No flavour exports the UNSITED cache calls at all: every suite that
# loads a stub proves the module never resolves them.)
cc_binary(
    name = "libdaemon_stub_no_site.so",
    testonly = True,
    srcs = ["daemon_stub_lib.cc"],
    defines = ["PS_STUB_OMIT_SITE"],
    linkopts = select({
        "@platforms//os:linux": ["-nostdlib++"],
        "//conditions:default": [],
    }),
    # Windows exports come from the .def (the source exports plain
    # extern "C", POSIX-style; without it the DLL exports nothing).
    linkshared = True,
    linkstatic = True,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    visibility = ["//visibility:public"],
    win_def_file = "daemon_stub_no_site.def",
)

# The ABI floor and the published layout the module binds: a library below
# 1.14, and one that reports it without the sited cache calls or the three
# purge-time calls, are refused; the notification parameters are the
# published 88 bytes with the site and flags where the peer reads them. The
# rest of the HTML serve set is bound only whole, and its absence never
# refuses a library.
pagespeed_cc_test(
    name = "daemon_abi_test",
    srcs = ["daemon_abi_test.cc"],
    data = [
        ":libdaemon_stub.so",
        ":libdaemon_stub_html_serve.so",
        ":libdaemon_stub_html_serve_15.so",
        ":libdaemon_stub_html_serve_15_partial.so",
        ":libdaemon_stub_html_serve_16.so",
        ":libdaemon_stub_html_serve_16_partial.so",
        ":libdaemon_stub_html_serve_17.so",
        ":libdaemon_stub_html_serve_partial.so",
        ":libdaemon_stub_no_site.so",
    ],
    shard_count = 1,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    deps = [
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:daemon_markdown_reasons",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:daemon_stub_test_util",
    ],
)

# The injected-verdict fake for the HTML cache engine's tests: every entry
# point of the HTML serve set answers what a case injects and records its
# arguments; everything else forwards to the stub library.
pagespeed_cc_test(
    name = "injected_verdict_daemon_abi_test",
    srcs = [
        "injected_verdict_daemon_abi.h",
        "injected_verdict_daemon_abi_test.cc",
        "recording_daemon_abi.h",
    ],
    data = [":libdaemon_stub.so"],
    shard_count = 1,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    deps = [
        "//pagespeed/system:daemon_adapter",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:daemon_stub_test_util",
    ],
)

# The HTML cache engine runner: every engine row of the conformance cases,
# run on the real engine over the injected-verdict fake library, an
# in-memory volume and the real PurgeSet.  No library is loaded.
pagespeed_cc_test(
    name = "daemon_html_conformance_test",
    srcs = [
        "daemon_html_conformance_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    data = ["//test/system/daemon_html:conformance_cases.json"],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_agent_class",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_observer",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/http:agent_vectors",
        "@boringssl//:crypto",
        "@jsoncpp",
    ],
)

# The same runner over the degrade and fault rows, with the stub library
# (a real binding loaded through LoadDaemonAbi) answering instead of the fake.
pagespeed_cc_test(
    name = "daemon_html_conformance_stub_test",
    srcs = [
        "daemon_html_conformance_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    copts = ["-DDAEMON_HTML_CONFORMANCE_ON_STUB"],
    data = [
        ":libdaemon_stub_html_policy.so",
        ":libdaemon_stub_html_serve.so",
        ":libdaemon_stub_html_serve_15.so",
        ":libdaemon_stub_html_serve_17.so",
        "//test/system/daemon_html:conformance_cases.json",
    ],
    shard_count = 1,
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:daemon_html_agent_class",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_observer",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/http:agent_vectors",
        "//test/pagespeed/system:daemon_stub_test_util",
        "@boringssl//:crypto",
        "@jsoncpp",
    ],
)

# The purge state the HTML cache engine reads from a server's options.
pagespeed_cc_test(
    name = "cache_flush_file_test",
    srcs = ["cache_flush_file_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:cache_flush_file",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

pagespeed_cc_test(
    name = "daemon_html_purge_source_test",
    srcs = ["daemon_html_purge_source_test.cc"],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_purge_source",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The file purge fence: what an admin purge does to the optimizer's copies of
# the files a server serves in place.
pagespeed_cc_test(
    name = "daemon_file_purge_fence_test",
    srcs = [
        "daemon_file_purge_fence_test.cc",
        "fake_daemon_volume.h",
    ],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_file_purge_fence",
        "//pagespeed/system:daemon_html_purge_observer",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The one thread per server process that refreshes every file purge fence of
# the process on Apache and IIS.
pagespeed_cc_test(
    name = "daemon_file_purge_refresher_test",
    srcs = [
        "daemon_file_purge_refresher_test.cc",
        "fake_daemon_volume.h",
    ],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_file_purge_fence",
        "//pagespeed/system:daemon_file_purge_refresher",
        "//pagespeed/system:daemon_html_purge_observer",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The HTML cache engine's own pieces: purge keys, the oracle's fail-closed
# epoch and clamp, the byte budget, and the degrade path.
pagespeed_cc_test(
    name = "daemon_html_engine_test",
    srcs = [
        "daemon_html_engine_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    data = ["//test/system/daemon_html:policy_rule_vectors.json"],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_file_purge_fence",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_observer",
        "//pagespeed/system:daemon_html_serve_gaps",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@boringssl//:crypto",
    ],
)

# The missing-piece table, and the truth table proving that naming every
# missing piece changed no serve decision.
pagespeed_cc_test(
    name = "daemon_html_serve_gaps_test",
    srcs = ["daemon_html_serve_gaps_test.cc"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/system:daemon_html_serve_gaps",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# DaemonHtmlCachePolicy: the line grammar, the stored form, matching, the
# canonical-path check, the startup note, the shared vectors and the
# matcher's cost.
pagespeed_cc_test(
    name = "daemon_html_path_rules_test",
    srcs = ["daemon_html_path_rules_test.cc"],
    data = ["//test/system/daemon_html:policy_rule_vectors.json"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:daemon_html_path_rules",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@jsoncpp",
    ],
)

# The DaemonHtmlCachePolicy fuzz harness over its checked-in seeds: the
# sanitizer-less floor that runs with the unit tests.
cc_test(
    name = "daemon_html_path_rules_fuzz_replay_test",
    srcs = ["//pagespeed/system:daemon_html_path_rules_fuzz.cc"],
    args = ["$(locations //tools/path-rules-corpus:seeds)"],
    data = ["//tools/path-rules-corpus:seeds"],
    linkstatic = True,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:daemon_html_path_rules",
    ],
)

# The HTML cache circuit breaker: its record file (fail closed), trips,
# adoption, compare-and-clear re-arm across processes, and the engine's
# trip of each invariant counter.
pagespeed_cc_test(
    name = "daemon_html_breaker_test",
    srcs = [
        "daemon_html_breaker_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_breaker",
        "//pagespeed/system:daemon_html_engine",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The HTML cache engine's ticks on a thread of their own (Apache, IIS): a
# request posts them and never waits for the purge-epoch file; one tick of a
# kind at a time; shutdown drops queued ticks and waits for the running one.
pagespeed_cc_test(
    name = "daemon_html_tick_runner_test",
    srcs = [
        "daemon_html_tick_runner_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_breaker",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_tick_runner",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The HTML cache engine's coded Markdown answers (C API 1.16): the coding
# the library chose, the coded copy read by exact id, its headers and tag,
# the second coding, the compress demand, and the plain copy below 1.16.
pagespeed_cc_test(
    name = "daemon_html_markdown_coding_test",
    srcs = [
        "daemon_html_markdown_coding_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_observer",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The unconditional Markdown request counters on the engine: each bucket
# for its reason, the parent_stale split, conditional and HEAD requests
# counted in none, and a reason with no row counted as unmapped.
pagespeed_cc_test(
    name = "daemon_markdown_unconditional_test",
    srcs = [
        "daemon_markdown_unconditional_test.cc",
        "fake_daemon_volume.h",
        "injected_verdict_daemon_abi.h",
        "recording_daemon_abi.h",
    ],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_observer",
        "//pagespeed/system:daemon_markdown_reasons",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The unconditional Markdown counters' reason table: a row for every
# registered reason, the bucket statistics registered, the dependent rows.
pagespeed_cc_test(
    name = "daemon_markdown_reasons_test",
    srcs = ["daemon_markdown_reasons_test.cc"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_markdown_reasons",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# Every reason name the engine's source assigns has a row in the table.
pagespeed_cc_test(
    name = "daemon_markdown_reasons_source_test",
    srcs = ["daemon_markdown_reasons_source_test.cc"],
    data = ["//pagespeed/system:daemon_html_engine_src"],
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:daemon_markdown_reasons",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The HTML cache engine and live conformance cases parse and keep the
# documented row shape.
pagespeed_cc_test(
    name = "daemon_html_conformance_cases_test",
    srcs = ["daemon_html_conformance_cases_test.cc"],
    data = ["//test/system/daemon_html:conformance_cases.json"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@jsoncpp",
    ],
)

# The agent class for the HTML cache serve scope: the shared vectors, the
# signature verdicts, the counters and the once-per-request slot.
pagespeed_cc_test(
    name = "daemon_html_agent_class_test",
    srcs = ["daemon_html_agent_class_test.cc"],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/http:known_agent_table",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_agent_class",
        "//test/pagespeed/kernel/http:agent_vectors",
    ],
)

# The HTML cache latency histograms: the fall-through reason table, the
# record helper, the once-per-request slot and the bucket layout.
pagespeed_cc_test(
    name = "daemon_html_latency_test",
    srcs = ["daemon_html_latency_test.cc"],
    shard_count = 1,
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/sharedmem",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_agent_class",
        "//pagespeed/system:daemon_html_engine",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# Every notification the in-place arms send, through the one builder: never
# HTML, flags exactly from-module, never an agent request, never the llms.txt
# mask, always the request's site.
pagespeed_cc_test(
    name = "daemon_notify_never_html_test",
    srcs = [
        "daemon_notify_never_html_test.cc",
        "recording_daemon_abi.h",
    ],
    data = [":libdaemon_stub.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/system:daemon_record_arm",
        "//pagespeed/system:daemon_serve_arm",
        "//pagespeed/system:site_cache_fragment",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

# Optimizer-daemon adapter startup: the volume-sizing mirror (match starts,
# divergence refuses), the degrade path when the daemon is absent or
# unreachable, and the RAM-tier floor the adapter opens the shared volume
# with. The reachability case binds a real endpoint per platform: an AF_UNIX
# socket on POSIX, a named pipe on Windows.
pagespeed_cc_test(
    name = "daemon_adapter_test",
    srcs = ["daemon_adapter_test.cc"],
    data = [
        ":libdaemon_stub.so",
        ":libdaemon_stub_html_policy.so",
        ":libdaemon_stub_no_generation.so",
        ":libdaemon_stub_no_last_error.so",
        ":libdaemon_stub_no_varies_accept.so",
        ":libdaemon_stub_unsized.so",
    ],
    # Sharded so the small/short budget applies per shard (issue #270): the
    # suite outgrew one 60 s bucket on loaded runners. Several cases pay the
    # probe's 2 s connect deadline live, and gtest's index-based shard split
    # spreads them, so no shard holds more than a few. Safe to split: every
    # case is self-contained -- the fixture resets the process-wide
    # announcement and socket-verdict latches before each case, and socket
    # paths are unique per process, so no case depends on another (each shard
    # runs as its own process).
    shard_count = 4,
    # Kept small on purpose: the 60 s bucket, now per shard, still bounds a
    # regressed probe (a hang) far tighter than the medium default.
    size = "small",
    target_compatible_with = select({
        "@platforms//os:linux": [],
        "@platforms//os:windows": [],
        "//conditions:default": ["@platforms//:incompatible"],
    }),
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:daemon_record_arm",
        "//pagespeed/system:daemon_serve_arm",
        "//pagespeed/system:optimizer_volume_state",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:daemon_stub_test_util",
    ],
)

# The published state of the optimizer's cache volume (what the admin console
# reads): several processes, their ends, a reload, a jump of the clock.
pagespeed_cc_test(
    name = "optimizer_volume_state_test",
    size = "small",
    srcs = ["optimizer_volume_state_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/sharedmem",
        "//pagespeed/kernel/util",
        "//pagespeed/system:optimizer_volume_state",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# One optimizer-daemon adapter per distinct (socket, volume) pair, shared by
# every server context that names it (issue #627). No I/O: the cases stay on
# the adapter's unconfigured and half-configured paths.
pagespeed_cc_test(
    name = "daemon_adapter_pool_test",
    srcs = ["daemon_adapter_pool_test.cc"],
    size = "small",
    deps = [
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:daemon_health",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The record arm: the gate's rules, driven through the REAL client-library
# binder against the real dlopen-able stand-in, so the peer's validation is
# what answers rather than an in-process fake of it.
pagespeed_cc_test(
    name = "daemon_record_arm_test",
    srcs = ["daemon_record_arm_test.cc"],
    data = [":libdaemon_stub.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/system:daemon_record_arm",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

# The daemon-side in-place recorder: the seam between a real ResponseHeaders
# and the record gate's input, the checks that run before the gate, and the
# self-owned lifecycle. Driven through the real client-library loader against
# the real dlopen-able stand-in, like the gate's own suite.
pagespeed_cc_test(
    name = "daemon_ipro_recorder_test",
    srcs = [
        "daemon_ipro_recorder_test.cc",
        "recording_daemon_abi.h",
    ],
    data = [":libdaemon_stub.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/system:daemon_record_arm",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/http:http_test_base",
        "//test/pagespeed/system:test_base_core",
    ],
)

# The serve arm: which stored entry is handed back for one request, and the
# validator / `Vary` / `Cache-Control` state that goes with it. Driven
# through the real client-library loader against the real dlopen-able
# stand-in, whose selector reproduces the peer's scoring arithmetic with the
# format disqualify playable in BOTH generations (the peer's tie-break is not
# modelled; no case scores a positive tie):
# by default without the format disqualify, because an always-disqualifying
# stand-in would make this arm's own disqualify unreachable and every case
# here green by construction, and with it where a case pins what the current
# peer does (no compatible member, so nothing is selected at all).
pagespeed_cc_test(
    name = "daemon_serve_arm_test",
    srcs = [
        "daemon_serve_arm_test.cc",
        "fake_daemon_volume.h",
        "recording_daemon_abi.h",
    ],
    data = [
        ":libdaemon_stub.so",
        ":libdaemon_stub_no_generation.so",
    ],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/system:daemon_file_purge_fence",
        "//pagespeed/system:daemon_serve_arm",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

# A byte-exact golden of the statistics JSON the admin console consumes; the
# console's own fixtures copy the golden verbatim.
pagespeed_cc_test(
    name = "stats_json_dump_test",
    srcs = ["stats_json_dump_test.cc"],
    data = ["testdata/stats_json.global.golden"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

# The in-place record gate: the disposition mapping, and that the classic
# recorder is not CONSTRUCTED on either daemon substrate.
pagespeed_cc_test(
    name = "ipro_record_gate_test",
    srcs = ["ipro_record_gate_test.cc"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/system:daemon_adapter",
        "//test/pagespeed/system:test_base_core",
    ],
)

# Optimization thread-count policy: the effective-CPU-budget
# arithmetic (min of online CPUs / affinity mask / cgroup quota), the cgroup
# file parsing, and the budget formula.  Pure unit test -- no server, no
# container, no dependence on the host's core count.
pagespeed_cc_test(
    name = "optimization_thread_policy_test",
    srcs = ["optimization_thread_policy_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/system:optimization_thread_policy",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The admin local-request decision and the shared forwarding-header list.
pagespeed_cc_test(
    name = "admin_local_request_test",
    srcs = ["admin_local_request_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:admin_local_request",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# BlockPurges and IgnoreClientDirectives: the table of cases every
# implementation of the two decisions runs.
pagespeed_cc_test(
    name = "operator_notices_test",
    srcs = ["operator_notices_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/system:operator_notices",
        "//pagespeed/system:operator_policy",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

pagespeed_cc_test(
    name = "operator_policy_test",
    srcs = ["operator_policy_test.cc"],
    data = ["testdata/operator_policy_cases.json"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/system:operator_policy",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@jsoncpp",
    ],
)

# FetchHttps keyword parsing shared by every fetcher, IIS included.
pagespeed_cc_test(
    name = "https_fetch_options_test",
    srcs = ["https_fetch_options_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:https_fetch_options",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The module entity tag rule every port applies to upstream conditionals.
pagespeed_cc_test(
    name = "module_entity_tags_test",
    srcs = ["module_entity_tags_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:module_entity_tags",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The in-place URL agreement shared by the nginx and Apache ports, with the
# readings each server produces.
pagespeed_cc_test(
    name = "inplace_url_agreement_test",
    srcs = ["inplace_url_agreement_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/http",
        "//pagespeed/system:inplace_url_agreement",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/http:url_backend_testing",
    ],
)

# The host a serve is recorded under: the optimizer's host-name rule and the
# configured-names rule, with the shapes real servers and clients produce.
# POSIX only: symbolic links, FIFOs and hard links.
pagespeed_cc_test(
    name = "file_owner_test",
    srcs = ["file_owner_test.cc"],
    shard_count = 1,
    target_compatible_with = select({
        "@platforms//os:windows": ["@platforms//:incompatible"],
        "//conditions:default": [],
    }),
    deps = [
        "//pagespeed/system:file_owner",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

pagespeed_cc_test(
    name = "serve_host_names_test",
    srcs = ["serve_host_names_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/system:serve_host_names",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

pagespeed_cc_test(
    name = "site_cache_fragment_test",
    srcs = ["site_cache_fragment_test.cc"],
    shard_count = 1,
    deps = [
        ":test_base_core",
        "//pagespeed/system:site_cache_fragment",
    ],
)

# What a public admin console may see of the server's paths and internal
# addresses: the shapes that are shortened and the ones that must stay.
pagespeed_cc_test(
    name = "admin_path_shortener_test",
    srcs = [
        "admin_path_shortener_test.cc",
        "query_mask_test.cc",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:admin_path_shortener",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# What a per-host admin console may see of the optimizer's statistics: the
# fold, the 64-bit sums and every malformed or hostile answer.
pagespeed_cc_test(
    name = "daemon_site_filter_test",
    srcs = ["daemon_site_filter_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:daemon_site_filter",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# SystemRewriteDriverFactory thread-count autodetection tests: what
# NumRewriteThreads / NumExpensiveRewriteThreads resolve to on each port
# shape, and that an explicit setting always wins over the detected default.
pagespeed_cc_test(
    name = "system_rewrite_driver_factory_test",
    srcs = ["system_rewrite_driver_factory_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/system:optimization_thread_policy",
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/system:test_base_core",
    ],
)

# SystemRewriteOptions unit tests (incl. the StrictAdminAccess opt-in gate,
# shared across all server ports). The file was present in the tree but not
# built by any target; wire it so its cases actually run.
pagespeed_cc_test(
    name = "system_rewrite_options_test",
    srcs = ["system_rewrite_options_test.cc"],
    shard_count = 1,
    deps = [
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/system:test_base_core",
    ],
)

# The Web Bot Auth conformance suite: the vectors every port's adapter test
# runs through its own request view, and the service they expect.
pagespeed_cc_test_library(
    name = "webbotauth_conformance",
    srcs = ["webbotauth_conformance.cc"],
    hdrs = ["webbotauth_conformance.h"],
    data = ["//test/pagespeed/kernel/webbotauth:testdata/wba_conformance.json"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/system:webbotauth_service",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/base:pagespeed_gtest",
        "@jsoncpp",
    ],
)

# A test signer: a fixed Ed25519 keypair, its JWK and thumbprint, and signed
# Web Bot Auth headers.
pagespeed_cc_test_library(
    name = "webbotauth_test_signer",
    srcs = ["webbotauth_test_signer.cc"],
    hdrs = ["webbotauth_test_signer.h"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "@ed25519",
    ],
)

# The Web Bot Auth service through a plain header view: the conformance
# vectors, the one counter writer, the label and the agent-class mapping.
pagespeed_cc_test(
    name = "webbotauth_service_test",
    srcs = ["webbotauth_service_test.cc"],
    shard_count = 1,
    deps = [
        ":webbotauth_conformance",
        ":webbotauth_test_signer",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/util",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/kernel/webbotauth:webbotauth_counter",
        "//pagespeed/system:daemon_html_agent_class",
        "//pagespeed/system:webbotauth_service",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@jsoncpp",
    ],
)

# The WebBotAuth* options are parsed on every port but only nginx acts on
# them: a source pin that Apache and IIS do not read them, that the shared
# code builds the Web Bot Auth service only for a server type that supports
# it, and that nginx reports support. Text only; links nothing from the
# ports. The Envoy build of the same source is in test/pagespeed/envoy.
pagespeed_cc_test(
    name = "webbotauth_options_inert_pin_test",
    srcs = ["webbotauth_options_inert_pin_test.cc"],
    data = [
        "//pagespeed/apache:apache_port_sources",
        "//pagespeed/iis:iis_module_srcs",
        "//pagespeed/nginx:nginx_sources",
        "//pagespeed/system:system_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Configurations written for 1.13, 1.14 and ngx_pagespeed keep loading: a
# corpus of their directives (testdata/legacy_config/) applied the way each
# port applies them. One source, built once per port: option registration is
# process-wide, so the nginx view (SystemRewriteOptions) and the Apache view
# (ApacheConfig) need separate binaries. Each reads its port parser's source
# to pin the steps it follows. Linux only, like ApacheConfig.
pagespeed_cc_test(
    name = "legacy_config_compat_nginx_test",
    srcs = ["legacy_config_compat_test.cc"],
    data = [
        "testdata/legacy_config/nginx.conf",
        "//pagespeed/nginx:ngx_rewrite_options_src",
    ],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

pagespeed_cc_test(
    name = "legacy_config_compat_apache_test",
    srcs = ["legacy_config_compat_test.cc"],
    copts = ["-DLEGACY_CONFIG_APACHE"],
    data = [
        "testdata/legacy_config/apache.conf",
        "//pagespeed/apache:mod_instaweb_src",
    ],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//pagespeed/apache:apache_core",
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/system:test_base_core",
    ],
)

# DaemonHtmlCache report-only through the HTML cache engine: what the module
# does with the policy's answers, against the dlopen-able stand-in, and the
# decision line's vhost_added.
pagespeed_cc_test(
    name = "daemon_html_report_test",
    srcs = [
        "daemon_html_report_test.cc",
        "recording_daemon_abi.h",
    ],
    data = [
        ":libdaemon_stub.so",
        ":libdaemon_stub_html_policy.so",
    ],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        ":daemon_stub_test_util",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_decision_log",
        "//pagespeed/system:daemon_html_engine",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The decision log writer thread failing to start: the line is dropped and the
# next one starts it. A binary of its own, so no earlier test has started it.
pagespeed_cc_test(
    name = "daemon_html_decision_log_writer_start_test",
    srcs = ["daemon_html_decision_log_writer_start_test.cc"],
    data = [":libdaemon_stub_html_policy.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        ":daemon_stub_test_util",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_decision_log",
        "//pagespeed/system:daemon_html_engine",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The decision log writer thread blocks every signal, though the request
# thread that starts it does not. A binary of its own, so it starts the writer.
pagespeed_cc_test(
    name = "daemon_html_decision_log_writer_signal_test",
    srcs = ["daemon_html_decision_log_writer_signal_test.cc"],
    data = [":libdaemon_stub_html_policy.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        ":daemon_stub_test_util",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_decision_log",
        "//pagespeed/system:daemon_html_engine",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The rule_packs decision log: dedup, the daily cap, retention, the date
# rollover, and whole lines from several processes (threads on Windows)
# appending to one file.
pagespeed_cc_test(
    name = "rule_pack_decision_log_test",
    srcs = ["rule_pack_decision_log_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:rule_pack_decision_log",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "@com_google_absl//absl/strings",
    ],
)

# The Rule packs admin page: the bounded read of the decision-log tail, the
# row filters and the escaped rendering.
pagespeed_cc_test(
    name = "rule_pack_admin_view_test",
    srcs = ["rule_pack_admin_view_test.cc"],
    shard_count = 1,
    deps = [
        "//test/pagespeed/system:test_base_core",
        "@com_google_absl//absl/strings",
    ],
)

# The per-process rule pack cache: lazy loading, the recheck interval,
# reload on change, a bad reload keeping the last good pack, two paths to
# one file, and the decision-log line and key.
pagespeed_cc_test(
    name = "rule_pack_signature_test",
    srcs = ["rule_pack_signature_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/packs:signature_format",
        "//pagespeed/system:rule_pack_signature",
        "@boringssl//:crypto",
        "@com_google_absl//absl/strings",
    ],
)

pagespeed_cc_test(
    name = "rule_pack_store_test",
    srcs = ["rule_pack_store_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/packs:decision",
        "//pagespeed/kernel/packs:kind_registry",
        "//pagespeed/kernel/packs:pack",
        "//pagespeed/kernel/packs:signature_format",
        "//pagespeed/kernel/packs:template",
        "//test/net/instaweb/rewriter:test_base",
        "//test/pagespeed/system:test_base_core",
        "@boringssl//:crypto",
        "@com_google_absl//absl/strings",
    ] + select({
        "@platforms//os:windows": [],
        "//conditions:default": ["//pagespeed/kernel/thread:pthread_thread"],
    }),
)
