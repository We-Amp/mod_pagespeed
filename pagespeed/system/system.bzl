# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""Bazel macro for generating the full (memcached-capable) system library targets."""

def pagespeed_system_library(name, **kwargs):
    """Generate a system library target for a POSIX server port.

    This creates a cc_library equivalent to the main `system` target. Used to
    produce the port-specific variants (nginx, apache) without duplicating
    BUILD logic.

    Args:
        name: Target name.
        **kwargs: Additional arguments passed to cc_library.
    """
    native.cc_library(
        name = name,
        srcs = SYSTEM_CORE_SRCS + SYSTEM_GENERATED_SRCS + select({
            "@platforms//os:linux": ["memcached_cache.cc"],
            "//conditions:default": [],
        }),
        hdrs = SYSTEM_CORE_HDRS + select({
            "@platforms//os:linux": ["memcached_cache.h"],
            "//conditions:default": [],
        }),
        copts = [
            "-Wno-trigraphs",  # Generated html_admin_console.cc contains ??X sequences
        ] + select({
            "@platforms//os:linux": [],
            "//conditions:default": ["-DPAGESPEED_ENABLE_MEMCACHED=0"],
        }),
        visibility = ["//visibility:public"],
        deps = SYSTEM_CORE_DEPS + select({
            "@platforms//os:linux": [
                ":memcached_cache",
                "//bazel:libmemcached",
            ],
            "//conditions:default": [],
        }),
        **kwargs
    )

# Canonical definitions of the shared file/dep lists.
# These are loaded by both the macro above and the BUILD file.
SYSTEM_CORE_SRCS = [
    "add_headers_fetcher.cc",
    "admin_daemon_handler.cc",
    "admin_site.cc",
    "external_server_spec.cc",
    "in_place_resource_recorder.cc",
    "ipro_record_gate.cc",
    "loopback_ip.cc",
    "loopback_route_fetcher.cc",
    "redis_cache.cc",
    "rule_pack_admin_view.cc",
    "rule_pack_store.cc",
    "shared_announcement_set.cc",
    "system_cache_path.cc",
    "system_caches.cc",
    "system_message_handler.cc",
    "system_request_context.cc",
    "system_rewrite_driver_factory.cc",
    "system_server_context.cc",
    "system_thread_system.cc",
]

SYSTEM_GENERATED_SRCS = [
    ":html_admin_console",
]

SYSTEM_CORE_HDRS = [
    "add_headers_fetcher.h",
    "admin_daemon_handler.h",
    "admin_site.h",
    "external_server_spec.h",
    "in_place_resource_recorder.h",
    "ipro_record_gate.h",
    "loopback_ip.h",
    "loopback_route_fetcher.h",
    "redis_cache.h",
    "rule_pack_admin_view.h",
    "rule_pack_store.h",
    "shared_announcement_set.h",
    "system_cache_path.h",
    "system_caches.h",
    "system_message_handler.h",
    "system_request_context.h",
    "system_rewrite_driver_factory.h",
    "system_server_context.h",
    "system_thread_system.h",
]

SYSTEM_CORE_DEPS = [
    ":admin_path_shortener",
    ":cache_flush_file",
    ":daemon_health",
    ":daemon_html_agent_class",
    ":daemon_html_breaker",
    ":daemon_html_purge_observer",
    ":daemon_reader",
    ":daemon_site_filter",
    "//pagespeed/kernel/http:compressed_body",
    ":ipro_recorder",
    ":external_server_spec",
    ":operator_notices",
    ":optimization_thread_policy",
    ":optimizer_volume_state",
    ":prometheus_metrics",
    ":redis_cache",
    ":file_owner",
    ":rule_pack_decision_log",
    ":rule_pack_signature",
    ":serve_host_names",
    ":system_rewrite_options",
    ":webbotauth_service",
    "//net/instaweb/http",
    "//net/instaweb/rewriter",
    "//net/instaweb/rewriter:rule_packs",
    "//pagespeed/kernel/cache:cyclone_cache",
    "//pagespeed/kernel/packs:decision",
    "//pagespeed/kernel/packs:engine_version",
    "//pagespeed/kernel/packs:pack",
    "//pagespeed/kernel/packs:matcher",
    "//pagespeed/kernel/packs:pack_host",
    "//pagespeed/kernel/packs:pack_overlap",
    "//pagespeed/kernel/packs:pack_loader",
    "//pagespeed/kernel/packs:template",
    "//pagespeed/kernel/sharedmem",
    "//pagespeed/kernel/util",
    "//third_party/redis-crc",
    "@hiredis",
    "@jsoncpp",
    # rule_pack_store.cc hashes pack files with SHA-256.
    "@boringssl//:crypto",
    "@com_google_absl//absl/status:statusor",
    "@com_google_absl//absl/strings",
]
