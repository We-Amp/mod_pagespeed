load("@rules_cc//cc:defs.bzl", "cc_binary", "cc_library")
load(":system.bzl", "pagespeed_system_library", "SYSTEM_CORE_SRCS", "SYSTEM_GENERATED_SRCS", "SYSTEM_CORE_HDRS", "SYSTEM_CORE_DEPS")

# =============================================================================
# Admin Console SPA embedding
# =============================================================================
# The Svelte 5 SPA is built outside Bazel (pagespeed/system/console/build.sh),
# so no node runs inside Bazel. CI builds it from source on every run and puts
# admin_console.html in place before Bazel runs; the checked-in copy is a
# snapshot for builds from a git checkout, refreshed at each release freeze.
# This genrule converts it to a C++ string constant via data2c.
genrule(
    name = "html_admin_console",
    srcs = ["console/admin_console.html"],
    outs = ["html_admin_console.cc"],
    cmd = "$(location //net/instaweb/js:data2c) --data_file=$< --c_file=$@ --varname=HTML_admin_console",
    tools = ["//net/instaweb/js:data2c"],
)

licenses(["notice"])  # Apache 2

# Common source file lists (SYSTEM_CORE_SRCS, SYSTEM_GENERATED_SRCS,
# SYSTEM_CORE_HDRS, SYSTEM_CORE_DEPS) are loaded from system.bzl above.
# Edit them there — that is the single source of truth.

# =============================================================================
# Optimization thread-count policy.
# Standalone so the effective-CPU-budget detection and the budget arithmetic
# can be unit-tested without a server, a container, or a particular host.
# =============================================================================
cc_library(
    name = "optimization_thread_policy",
    srcs = ["optimization_thread_policy.cc"],
    hdrs = ["optimization_thread_policy.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# =============================================================================
# The host a serve is recorded under: the optimizer's host-name rule, and the
# rule that only a name the site's configuration lists is ever used.  Pure,
# so it is unit-tested on its own; every port's serving and admin paths call
# it with the names that port's own configuration record gives.
# =============================================================================
# The multi-process JSON-lines decision log of the rule_packs filter
# (O_APPEND writes, daily files, per-process dedup, a daily cap, retention).
cc_library(
    name = "rule_pack_decision_log",
    srcs = ["rule_pack_decision_log.cc"],
    hdrs = ["rule_pack_decision_log.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":file_owner",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Ed25519 verification of a rule pack against its signature sidecar and the
# configured trust keys.
cc_library(
    name = "rule_pack_signature",
    srcs = ["rule_pack_signature.cc"],
    hdrs = ["rule_pack_signature.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/packs:signature_format",
        "@boringssl//:crypto",
    ],
)

# The in-place URL agreement: the server's reading of the request and the
# module's must name the same path on the same host before a response is
# looked up or recorded in place.  A pure function over StringPiece, shared by
# the nginx and Apache ports and unit tested standalone
# (//test/pagespeed/system:inplace_url_agreement_test).
cc_library(
    name = "inplace_url_agreement",
    srcs = ["inplace_url_agreement.cc"],
    hdrs = ["inplace_url_agreement.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# The entity tags this module mints (psh-, psm-) and the request rule that
# strips them from every upstream conditional.  Shared by every port; free
# of any server's headers.
cc_library(
    name = "module_entity_tags",
    srcs = ["module_entity_tags.cc"],
    hdrs = ["module_entity_tags.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

cc_library(
    name = "serve_host_names",
    srcs = ["serve_host_names.cc"],
    hdrs = ["serve_host_names.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Gives what a server started as root creates to its workers' user.  POSIX;
# empty on Windows.
cc_library(
    name = "file_owner",
    srcs = ["file_owner.cc"],
    hdrs = ["file_owner.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The cache keyspace of a site without a CacheFragment of its own.
cc_library(
    name = "site_cache_fragment",
    srcs = ["site_cache_fragment.cc"],
    hdrs = ["site_cache_fragment.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@boringssl//:crypto",
    ],
)

# =============================================================================
# What a public admin console may see of the server's file-system paths and
# internal addresses: the configuration and log answers, shortened.
# =============================================================================
cc_library(
    name = "admin_path_shortener",
    srcs = [
        "admin_path_shortener.cc",
        "query_mask.cc",
    ],
    hdrs = [
        "admin_path_shortener.h",
        "query_mask.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@jsoncpp",
    ],
)

# =============================================================================
# What a per-host admin console may see of the optimizer's answers: the
# module's strict reading of an answer, narrowed to the console's own site.
# =============================================================================
cc_library(
    name = "daemon_site_filter",
    srcs = ["daemon_site_filter.cc"],
    hdrs = ["daemon_site_filter.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":serve_host_names",
        "//pagespeed/kernel/base:pagespeed_base",
        "@jsoncpp",
    ],
)

# =============================================================================
# The daemon health verdict, on its own, with no dependencies.
#
# Split out so a serving seam can read the verdict without taking on the
# run-time library binding that produces it -- or the link flag that binding
# needs. Every port has a serving seam; only the ports that actually run a
# startup check depend on :daemon_adapter.
# =============================================================================
cc_library(
    name = "daemon_health",
    hdrs = ["daemon_health.h"],
    visibility = ["//visibility:public"],
)

# =============================================================================
# The DaemonReader seam: the read-only interface between the
# admin console's /v1/daemon/* endpoints and the optimizer daemon's
# management API, on its own with no curl dependency.  Header-only so every
# port (including IIS, which has no daemon transport) can name the type; the
# UDS implementation lives in :curl_fetcher.
# =============================================================================
cc_library(
    name = "daemon_reader",
    hdrs = ["daemon_reader.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# =============================================================================
# The in-place recording lifecycle, as an interface.
#
# There are two substrates that record an origin response -- this module's own
# cache, and the optimizer daemon's shared one -- and they share nothing but
# the order a server drives them in. That order is the server's, not either
# implementation's, which is what makes it worth naming as a type.
#
# Header-only and on its own so the daemon-side implementation can depend on
# the lifecycle without depending on the system library, which depends on it.
# =============================================================================
cc_library(
    name = "ipro_recorder",
    srcs = ["ipro_recorder.cc"],
    hdrs = ["ipro_recorder.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# =============================================================================
# Optimizer-daemon adapter: configuration, the volume-sizing mirror, and the
# health verdict the serving seams read.
#
# LICENSING BOUNDARY.  The optimizer daemon and its client library are a
# separate product under a different licence.  This target vendors nothing
# from that tree and links nothing from it: daemon_abi.h declares the handful
# of C entry points the adapter uses, and daemon_abi.cc binds them at RUN time
# with dlopen/dlsym against whatever daemon package the operator installed.
# There is deliberately no build-time dependency to add here, and adding one
# would also break the co-install contract -- this module must load and serve
# on a host with no daemon package at all.
#
# Standalone (not folded into the system library) so the startup logic can be
# unit-tested without a server, and so the -ldl link requirement stays scoped
# to the ports that actually run a startup check.  Only the Apache library
# depends on this; the enum the serving seams read lives in daemon_health.h,
# inside the system library, precisely so that depending on the VERDICT does
# not mean depending on the BINDING.
# =============================================================================
cc_library(
    name = "daemon_adapter",
    srcs = [
        "daemon_abi.cc",
        "daemon_adapter.cc",
        "daemon_adapter_pool.cc",
    ],
    hdrs = [
        "daemon_abi.h",
        "daemon_adapter.h",
        "daemon_adapter_pool.h",
    ],
    # daemon_health.h is NOT here -- see the :daemon_health target above.
    linkopts = select({
        "@platforms//os:windows": [],
        "//conditions:default": ["-ldl"],
    }),
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_health",
        ":optimizer_volume_state",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The statistics that say whether the server's processes can use the
# optimizer's cache volume. Not part of :daemon_adapter, because the system
# library registers them and must not depend on the binding.
cc_library(
    name = "optimizer_volume_state",
    srcs = ["optimizer_volume_state.cc"],
    hdrs = ["optimizer_volume_state.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# =============================================================================
# The record arm: the gate that decides what may go into the optimizer
# daemon's shared cache for one origin response, and the writer that carries
# that decision out.
#
# Split from :daemon_adapter (startup) rather than folded into it, because the
# gate is a pure function and stays testable without a cache, a socket or a
# server -- and because the startup half must remain reachable from a port
# whose serving seam has not been swapped yet.
#
# The same LICENSING BOUNDARY as :daemon_adapter applies: nothing from the
# daemon's source tree is vendored and nothing from it is linked; every peer
# call goes through the run-time binding in daemon_abi.h.
# =============================================================================
cc_library(
    name = "daemon_record_arm",
    srcs = [
        "daemon_ipro_recorder.cc",
        "daemon_notify_params.cc",
        "daemon_record_arm.cc",
    ],
    hdrs = [
        "daemon_ipro_recorder.h",
        "daemon_notify_params.h",
        "daemon_purge_check.h",
        "daemon_record_arm.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/http:compressed_body",
        ":daemon_adapter",
        ":ipro_recorder",
        ":site_cache_fragment",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# The HTML cache's decision log: one writer thread per process, lines
# formatted by the library through the run-time binding.
cc_library(
    name = "daemon_html_decision_log",
    srcs = ["daemon_html_decision_log.cc"],
    hdrs = ["daemon_html_decision_log.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_adapter",
        ":rule_pack_decision_log",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The seam between the shared admin purge and the HTML cache engine, and the
# purge-key normalisation both use.  Pure; the system library depends on it.
cc_library(
    name = "daemon_html_purge_observer",
    srcs = ["daemon_html_purge_observer.cc"],
    hdrs = ["daemon_html_purge_observer.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The HTML cache circuit breaker: the per-site trip record beside the volume
# and the state machine that trips, adopts and re-arms it.  Depends on
# nothing of the engine, so the admin pages can reach it.
cc_library(
    name = "daemon_html_breaker",
    srcs = ["daemon_html_breaker.cc"],
    hdrs = ["daemon_html_breaker.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The agent class of a request for the HTML cache serve scope, and the HTML
# cache latency histograms its once-per-request slot records.
cc_library(
    name = "daemon_html_agent_class",
    srcs = [
        "daemon_html_agent_class.cc",
        "daemon_html_latency.cc",
    ],
    hdrs = [
        "daemon_html_agent_class.h",
        "daemon_html_latency.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http:known_agent_table",
    ],
)

# Web Bot Auth for a server, whatever its type: the request seam the ports
# adapt to, classification and the one writer of its counters, over the
# request-free verifier in //pagespeed/kernel/webbotauth.
cc_library(
    name = "webbotauth_service",
    srcs = ["webbotauth_service.cc"],
    hdrs = ["webbotauth_service.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_html_agent_class",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/webbotauth:key_directory_list",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/kernel/webbotauth:webbotauth_counter",
    ],
)

# What keeps the HTML cache from serving agents, each with its fix: the single
# source the console and pagespeed-doctor copy (test/doctor/serve_gap_tables.py).
cc_library(
    name = "daemon_html_serve_gaps",
    srcs = ["daemon_html_serve_gaps.cc"],
    hdrs = ["daemon_html_serve_gaps.h"],
    visibility = ["//visibility:public"],
)

# DaemonHtmlCachePolicy: the parser and matcher of the HTML cache's per-path
# rules.  Pure, so RewriteOptions can check a line when it reads it.
cc_library(
    name = "daemon_html_path_rules",
    srcs = ["daemon_html_path_rules.cc"],
    hdrs = ["daemon_html_path_rules.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@boringssl//:crypto",
    ],
)

# Memory-safety harness for the DaemonHtmlCachePolicy parser and matcher.
# Default build: deterministic main() that replays the files named on the
# command line; -DDAEMON_HTML_PATH_RULES_LIBFUZZER exposes
# LLVMFuzzerTestOneInput for -fsanitize=fuzzer. DEFAULT-OFF via the `manual`
# tag, like the other fuzz harnesses; the seed replay also runs as
# //test/pagespeed/system:daemon_html_path_rules_fuzz_replay_test.
#   bazel run --config=clang-asan -c opt //pagespeed/system:daemon_html_path_rules_fuzz -- \
#       tools/path-rules-corpus/seeds/*
exports_files(["daemon_html_path_rules_fuzz.cc"])

cc_binary(
    name = "daemon_html_path_rules_fuzz",
    srcs = ["daemon_html_path_rules_fuzz.cc"],
    tags = ["manual"],
    deps = [
        ":daemon_html_path_rules",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The HTML cache engine: store, Markdown serve and purge fence for every port,
# with every policy verdict from the library through the run-time binding.
# The same LICENSING BOUNDARY as :daemon_adapter applies.
cc_library(
    name = "daemon_html_engine",
    srcs = ["daemon_html_engine.cc"],
    hdrs = ["daemon_html_engine.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/http:compressed_body",
        ":daemon_adapter",
        ":daemon_html_agent_class",
        ":daemon_html_breaker",
        ":daemon_html_decision_log",
        ":daemon_html_path_rules",
        ":daemon_html_purge_observer",
        ":daemon_html_serve_gaps",
        ":daemon_markdown_reasons",
        ":daemon_record_arm",
        ":daemon_serve_arm",
        ":serve_host_names",
        ":site_cache_fragment",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "@boringssl//:crypto",
    ],
)

# The HTML cache engine's periodic ticks on one background thread, for the
# servers whose requests would otherwise run them inline (Apache, IIS).
cc_library(
    name = "daemon_html_tick_runner",
    srcs = ["daemon_html_tick_runner.cc"],
    hdrs = ["daemon_html_tick_runner.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_html_engine",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The unconditional Markdown request counters' reason table: one row per
# serve reason name, naming its bucket.  Header-only, no dependencies.
cc_library(
    name = "daemon_markdown_reasons",
    hdrs = ["daemon_markdown_reasons.h"],
    visibility = ["//visibility:public"],
)

# daemon_markdown_reasons_test reads the engine's source to find every
# reason name it assigns.
filegroup(
    name = "daemon_html_engine_src",
    srcs = ["daemon_html_engine.cc"],
    visibility = ["//test/pagespeed/system:__pkg__"],
)

# The purge state a server's options hold, as the HTML cache engine reads it.
cc_library(
    name = "cache_flush_file",
    srcs = ["cache_flush_file.cc"],
    hdrs = ["cache_flush_file.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

cc_library(
    name = "daemon_html_purge_source",
    srcs = ["daemon_html_purge_source.cc"],
    hdrs = ["daemon_html_purge_source.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":cache_flush_file",
        ":daemon_html_engine",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# What an admin purge does to the optimizer's copies of the files a server
# serves in place: the cache path's purge observer for one server context, and
# the purge check its record and serve arms ask.
cc_library(
    name = "daemon_file_purge_fence",
    srcs = ["daemon_file_purge_fence.cc"],
    hdrs = ["daemon_file_purge_fence.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_adapter",
        ":daemon_file_purge_refresher",
        ":daemon_health",
        ":daemon_html_engine",
        ":daemon_html_purge_observer",
        ":daemon_html_purge_source",
        ":daemon_record_arm",
        ":site_cache_fragment",
        ":system_rewrite_options",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The one thread per server process that refreshes the file purge fences on
# Apache and IIS.
cc_library(
    name = "daemon_file_purge_refresher",
    srcs = ["daemon_file_purge_refresher.cc"],
    hdrs = ["daemon_file_purge_refresher.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# The root process sets the statistics start-time gauge where the shared
# segment is created; that call site needs a live server to execute, so
# test/pagespeed/apache/daemon_seam_test.cc reads this source to pin it.
filegroup(
    name = "system_rewrite_driver_factory_src",
    srcs = ["system_rewrite_driver_factory.cc"],
    visibility = ["//visibility:public"],
)

# Every source here, read by test/pagespeed/system/
# webbotauth_options_inert_pin_test.cc to pin that the shared code acts on
# the WebBotAuth* options only for a server type that supports them.
filegroup(
    name = "system_sources",
    srcs = glob(["*.cc", "*.h"]),
    visibility = ["//visibility:public"],
)

# =============================================================================
# The serve arm: which stored entry this module may hand back for one
# request, and the response state that goes with it.
#
# Split from :daemon_record_arm for the same reason that one is split from
# :daemon_adapter -- the selection rules and the validator/`Vary`/
# `Cache-Control` composition are pure functions and stay testable without a
# cache, a socket or a server. It depends on the record arm rather than
# duplicating it because both arms apply the SAME two URL restrictions, and
# two copies of "which URLs name an entry we can be sure of" is exactly the
# drift that puts a write where no read looks.
#
# The same LICENSING BOUNDARY as :daemon_adapter applies.
# =============================================================================
cc_library(
    name = "daemon_serve_arm",
    srcs = ["daemon_serve_arm.cc"],
    hdrs = [
        "daemon_serve_arm.h",
        "siphash.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_adapter",
        ":daemon_record_arm",
        ":site_cache_fragment",
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# =============================================================================
# Fine-grained cache backend targets for faster incremental builds
# =============================================================================

# Shared utility for external server specifications (Redis/Memcached).
# No external dependencies - can be used independently.
cc_library(
    name = "external_server_spec",
    srcs = ["external_server_spec.cc"],
    hdrs = ["external_server_spec.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# SystemRewriteOptions on its own: the option class every server port
# configures, without the caches, fetchers and shared memory of the full
# system library.  The system libraries depend on it (the source is compiled
# in exactly one target), and so does the offline config linter in
# //pagespeed/tools/cli, which must link the real option parser and no
# network code.
cc_library(
    name = "system_rewrite_options",
    srcs = [
        "system_process_options.cc",
        "system_rewrite_options.cc",
    ],
    hdrs = [
        "system_process_options.h",
        "system_rewrite_options.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":cache_flush_file",
        ":external_server_spec",
        ":operator_policy",
        ":optimization_thread_policy",
        "//net/instaweb/rewriter:rewriter_core",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/util",
        "//pagespeed/kernel/webbotauth:key_directory_list",
    ],
)

# Circuit breaker for resource fetching reliability.
# Implements the circuit breaker pattern with CLOSED, OPEN, and HALF_OPEN states.
cc_library(
    name = "circuit_breaker",
    srcs = ["circuit_breaker.cc"],
    hdrs = ["circuit_breaker.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Circuit breaker wrapper for URL fetching.
# Wraps a UrlAsyncFetcher to apply circuit breaker logic.
cc_library(
    name = "circuit_breaker_fetcher",
    srcs = ["circuit_breaker_fetcher.cc"],
    hdrs = ["circuit_breaker_fetcher.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":circuit_breaker",
        "//net/instaweb/http",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# Redis cache backend. Depends on hiredis.
cc_library(
    name = "redis_cache",
    srcs = ["redis_cache.cc"],
    hdrs = ["redis_cache.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":external_server_spec",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/thread",
        "//third_party/redis-crc",
        "@hiredis",
    ],
)

# Memcached cache backend. Depends on libmemcached (Linux-only; libmemcached
# cannot build on macOS due to Envoy's -UDEBUG copt).
cc_library(
    name = "memcached_cache",
    srcs = ["memcached_cache.cc"],
    hdrs = ["memcached_cache.h"],
    target_compatible_with = ["@platforms//os:linux"],
    visibility = ["//visibility:public"],
    deps = [
        ":external_server_spec",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//bazel:libmemcached",
    ],
)

# =============================================================================
# Cache backend shared libraries (for dynamic loading)
# =============================================================================
# These can be loaded at runtime using dlopen/dlsym for configurations that
# need specific cache backends without linking them into the main binary.

cc_binary(
    name = "redis_cache.so",
    linkshared = True,
    linkstatic = True,
    visibility = ["//visibility:public"],
    deps = [":redis_cache"],
)

cc_binary(
    name = "memcached_cache.so",
    linkshared = True,
    linkstatic = True,
    target_compatible_with = ["@platforms//os:linux"],
    visibility = ["//visibility:public"],
    deps = [":memcached_cache"],
)

# =============================================================================
# Envoy-optimized system library
# =============================================================================

# Minimal system library for Envoy deployments.
# Excludes memcached_cache.cc (Redis is the preferred external cache).
# This reduces binary size and external dependencies.
cc_library(
    name = "system_envoy",
    srcs = SYSTEM_CORE_SRCS + SYSTEM_GENERATED_SRCS,
    hdrs = SYSTEM_CORE_HDRS,
    copts = [
        "-DPAGESPEED_ENABLE_MEMCACHED=0",
        "-Wno-trigraphs",  # Generated html_admin_console.cc contains ??X sequences
    ],
    visibility = ["//visibility:public"],
    deps = SYSTEM_CORE_DEPS,
)

# =============================================================================
# Windows-compatible system library
# =============================================================================

# Minimal system library for Windows cross-compilation.
# Excludes POSIX-only components:
#   - memcached_cache.cc (libmemcached is POSIX-only)
# Use this target for Windows IIS integration.
cc_library(
    name = "system_windows",
    srcs = SYSTEM_CORE_SRCS + SYSTEM_GENERATED_SRCS,
    hdrs = SYSTEM_CORE_HDRS,
    copts = [
        "-DPAGESPEED_ENABLE_MEMCACHED=0",
        "-Wno-trigraphs",  # Generated html_admin_console.cc contains ??X sequences
    ],
    visibility = ["//visibility:public"],
    deps = SYSTEM_CORE_DEPS + [
        "//pagespeed/kernel/thread:win_thread",
    ],
)

# =============================================================================
# Main system library (nginx) and Apache variant
# =============================================================================

# Core system library - APR-free.
# Includes memcached_cache.cc which is excluded from system_envoy and
# system_windows.
# Generated via pagespeed_system_library() macro in system.bzl.
pagespeed_system_library(name = "system")

# Apache-specific variant (same sources; kept as a distinct target so the
# Apache and nginx link graphs stay independently addressable).
pagespeed_system_library(name = "system_apache")


# The module's metrics in the Prometheus text format: the documented table and
# its writer.  No web-server types, so every port builds it.
cc_library(
    name = "prometheus_metrics",
    srcs = ["prometheus_metrics.cc"],
    hdrs = ["prometheus_metrics.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# Whether an admin request can only have been made on the server itself, and
# the request headers a proxy adds when it forwards one.  No web-server types,
# so every port builds it, IIS included.
cc_library(
    name = "admin_local_request",
    srcs = ["admin_local_request.cc"],
    hdrs = ["admin_local_request.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# Whether a cache purge that arrives over the network is carried out
# (BlockPurges).  No web-server types, so every port shares the decision.
cc_library(
    name = "operator_policy",
    srcs = ["operator_policy.cc"],
    hdrs = ["operator_policy.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

# What a server logs at the start about BlockPurges, IgnoreClientDirectives and
# the settings around them.
cc_library(
    name = "operator_notices",
    srcs = ["operator_notices.cc"],
    hdrs = ["operator_notices.h"],
    visibility = ["//visibility:public"],
    deps = [
        ":operator_policy",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
    ],
)

# FetchHttps keyword parsing shared by every fetcher (curl, the nginx native
# fetcher, the IIS WinHTTP fetcher).  No curl and no platform headers, so it
# builds on every platform.
cc_library(
    name = "https_fetch_options",
    srcs = ["https_fetch_options.cc"],
    hdrs = ["https_fetch_options.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

cc_library(
    name = "system_ca_file",
    srcs = ["system_ca_file.cc"],
    hdrs = ["system_ca_file.h"],
    visibility = ["//visibility:public"],
    deps = ["//pagespeed/kernel/base:pagespeed_base"],
)

cc_library(
    name = "curl_fetcher",
    srcs = [
        "curl_fetch.cc",
        "curl_url_async_fetcher.cc",
        "uds_daemon_reader.cc",
    ],
    hdrs = [
        "curl_fetch.h",
        "curl_url_async_fetcher.h",
        "uds_daemon_reader.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":daemon_reader",
        ":https_fetch_options",
        ":system_ca_file",
        "//net/instaweb/http",
        "//net/instaweb:net_instaweb_lib",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/http:fetch_limits",
        "//bazel:curl",
    ],
)

# Web Bot Auth / RSL-CAP key-directory fetches on the server side: the
# dedicated curl transport and the startup check of the fetch settings.
cc_library(
    name = "key_directory_fetch",
    srcs = ["key_directory_fetch.cc"],
    hdrs = ["key_directory_fetch.h"],
    target_compatible_with = select({
        "@platforms//os:windows": ["@platforms//:incompatible"],
        "//conditions:default": [],
    }),
    visibility = ["//visibility:public"],
    deps = [
        ":curl_fetcher",
        ":system_ca_file",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/webbotauth:webbotauth_netfetch",
        "//bazel:curl",
    ],
)

# The background key-directory warmers of one serving process, shared by the
# ports: one warmer per fetched key directory and cache path.
cc_library(
    name = "key_directory_warmers",
    srcs = ["key_directory_warmers.cc"],
    hdrs = ["key_directory_warmers.h"],
    target_compatible_with = select({
        "@platforms//os:windows": ["@platforms//:incompatible"],
        "//conditions:default": [],
    }),
    visibility = ["//visibility:public"],
    deps = [
        ":key_directory_fetch",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/webbotauth:key_directory_list",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/kernel/webbotauth:webbotauth_netfetch",
        "//pagespeed/kernel/webbotauth:webbotauth_warmer",
    ],
)


# The admin console's option allowlist and its secret-name pattern are a
# build input of the offline config linter (//pagespeed/tools/cli), which
# masks every value the console would mask.
exports_files(
    [
        "console/src/lib/data/safe-option-names.ts",
        "console/src/lib/utils/diagnostics.ts",
    ],
    visibility = [
        "//pagespeed/tools/cli:__pkg__",
        "//test/pagespeed/tools/cli:__pkg__",
    ],
)
