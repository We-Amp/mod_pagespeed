load("@rules_cc//cc:defs.bzl", "cc_library")

licenses(["notice"])  # Apache 2

# Linker version script to hide internal symbols (especially BoringSSL)
# from the shared library, preventing conflicts with mod_ssl's OpenSSL.
exports_files(
    ["mod_pagespeed.lds"],
    visibility = ["//visibility:public"],
)

# The post-config hook is the only place Apache resolves its thread counts,
# and that is one hand-written call that no unit test can reach.
# test/pagespeed/apache/apache_mpm_detection_test.cc reads this source to
# assert the call site still exists; see the test for why.
filegroup(
    name = "mod_instaweb_src",
    srcs = ["mod_instaweb.cc"],
    visibility = ["//visibility:public"],
)

# Same reason, one file over: the in-place seam's decision to ask the record
# gate rather than construct a recorder itself is a call site that needs a
# live httpd to execute.  test/pagespeed/apache/daemon_seam_test.cc reads this
# source to assert it still holds.
filegroup(
    name = "instaweb_handler_src",
    srcs = ["instaweb_handler.cc"],
    visibility = ["//visibility:public"],
)

# EVERY .cc in the port, for the pin that asserts no file here constructs the
# in-place recorder directly.  A glob rather than a list on purpose: the
# regression that pin exists to catch is a construction site appearing in a
# file nobody remembered to add.
filegroup(
    name = "apache_sources",
    srcs = glob(["*.cc"]),
    visibility = ["//visibility:public"],
)

# EVERY .cc and .h in the port, for the pin that asserts the port reads the
# WebBotAuth* options only through its Web Bot Auth adapter
# (test/pagespeed/system/webbotauth_options_inert_pin_test.cc).
filegroup(
    name = "apache_port_sources",
    srcs = glob(["*.cc", "*.h"]),
    visibility = ["//visibility:public"],
)

# APR initialization utilities and thread-compatible pool.
# (The APR memcached client lived here but was removed once the live
# memcached path moved to libmemcached via //pagespeed/system MemcachedCache;
# these remaining components use only @apr core, not @aprutil.)
cc_library(
    name = "apache_apr",
    srcs = [
        "apr_init.cc",
        "apr_thread_compatible_pool.cc",
    ],
    hdrs = [
        "apr_init.h",
        "apr_thread_compatible_pool.h",
    ],
    copts = select({
        # mac/x64 gen headers on Apple Silicon too, matching @apr's own
        # select in bazel/apr.bzl.
        "@platforms//os:macos": ["-Ithird_party/apr/gen/arch/mac/x64/include/"],
        "//bazel:linux_arm64": ["-Ithird_party/apr/gen/arch/linux/arm64/include/"],
        "//conditions:default": ["-Ithird_party/apr/gen/arch/linux/x64/include/"],
    }),
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/system:system_apache",
        "@apr",
    ],
)

# Which static asset a request names: both readings of the request path must
# agree and name a file directly under the static asset prefix -- a pure
# function over StringPiece, unit tested standalone
# (//test/pagespeed/apache:apache_static_asset_path_test). apache_core below
# compiles apache_static_asset_path.cc directly in its srcs, the way the
# nginx module targets compile their port's copy.
cc_library(
    name = "apache_static_asset_path",
    srcs = ["apache_static_asset_path.cc"],
    hdrs = ["apache_static_asset_path.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Core Apache library without mod_instaweb.cc.
# Use this for tests to avoid the static ApacheProcessContext in mod_instaweb.cc
# which conflicts with test infrastructure's RewriteTestBaseProcessContext.
# Linux-only: needs the host's Apache httpd headers (-I/usr/include/apache2),
# like every target in this package that includes httpd.h.
cc_library(
    name = "apache_core",
    target_compatible_with = ["@platforms//os:linux"],
    srcs = [
        "apache_admin_local_request.cc",
        "apache_conditional_stash.cc",
        "apache_daemon_html.cc",
        "apache_fetch.cc",
        "apache_message_handler.cc",
        "apache_mmap_bucket.cc",
        "apache_child_exit.cc",
        "apache_mpm_detection.cc",
        "apache_request_context.cc",
        "apache_rewrite_driver_factory.cc",
        "apache_self_fetch.cc",
        "apache_server_context.cc",
        "apache_slurp.cc",
        "apache_static_asset_path.cc",
        "apache_thread_system.cc",
        "apache_webbotauth.cc",
        "apache_writer.cc",
        "apr_timer.cc",
        "header_util.cc",
        "in_place_not_modified_vary_fetch.cc",
        "in_place_record_brigade.cc",
        "instaweb_context.cc",
        "instaweb_handler.cc",
        "log_message_handler.cc",
        "simple_buffered_apache_fetch.cc",
        "streaming_pagespeed_resource_fetch.cc",
    ],
    hdrs = [
        "apache_admin_local_request.h",
        "apache_conditional_stash.h",
        "apache_daemon_html.h",
        "apache_fetch.h",
        "apache_httpd_includes.h",
        "apache_logging_includes.h",
        "apache_message_handler.h",
        "apache_mmap_bucket.h",
        "apache_child_exit.h",
        "apache_mpm_detection.h",
        "apache_request_context.h",
        "apache_rewrite_driver_factory.h",
        "apache_self_fetch.h",
        "apache_server_context.h",
        "apache_static_asset_path.h",
        "apache_thread_system.h",
        "apache_webbotauth.h",
        "apache_writer.h",
        "apr_timer.h",
        "header_util.h",
        "html_flush_window.h",
        "in_place_not_modified_vary_fetch.h",
        "in_place_record_brigade.h",
        "instaweb_context.h",
        "instaweb_handler.h",
        "log_message_handler.h",
        "mod_instaweb.h",
        "simple_buffered_apache_fetch.h",
        "streaming_pagespeed_resource_fetch.h",
    ],
    copts = [
        "-I/usr/include/apache2/",
    ] + select({
        "//bazel:linux_arm64": [
            "-Ithird_party/aprutil/gen/arch/linux/arm64/include/",
            "-Ithird_party/apr/gen/arch/linux/arm64/include/",
        ],
        "//conditions:default": [
            "-Ithird_party/aprutil/gen/arch/linux/x64/include/",
            "-Ithird_party/apr/gen/arch/linux/x64/include/",
        ],
    }),
    visibility = ["//visibility:public"],
    deps = [
        ":apache_apr",
        ":apache_config",
        "//pagespeed/automatic",
        "//pagespeed/kernel/thread:event_scheduler",
        "//pagespeed/kernel/thread:libevent_dispatcher",
        "//pagespeed/system:system_apache",
        "//pagespeed/system:admin_local_request",
        # The startup check runs here, so THIS is where the daemon library
        # binding (and its -ldl) enters the build -- not in the system library
        # every port links.
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:daemon_file_purge_fence",
        "//pagespeed/system:daemon_file_purge_refresher",
        "//pagespeed/system:daemon_html_agent_class",
        "//pagespeed/system:daemon_html_engine",
        "//pagespeed/system:daemon_html_purge_source",
        "//pagespeed/system:daemon_html_tick_runner",
        "//pagespeed/system:daemon_record_arm",
        "//pagespeed/system:daemon_serve_arm",
        "//pagespeed/system:curl_fetcher",
        "//pagespeed/system:inplace_url_agreement",
        "//pagespeed/system:module_entity_tags",
        # apache_mpm_detection.cc and apache_rewrite_driver_factory.cc include
        # the thread-count policy header directly.
        "//pagespeed/system:optimization_thread_policy",
        "//pagespeed/system:serve_host_names",
        "//pagespeed/system:site_cache_fragment",
        # Web Bot Auth: the shared service, the verifier's verdicts and the
        # key-directory warmers (apache_webbotauth.cc).
        "//pagespeed/kernel/webbotauth:key_directory_list",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/kernel/webbotauth:webbotauth_counter",
        "//pagespeed/kernel/webbotauth:webbotauth_warmer",
        "//pagespeed/system:key_directory_fetch",
        "//pagespeed/system:key_directory_warmers",
        "//pagespeed/system:webbotauth_service",
        # @aprutil supplies the bucket-brigade glue (apr_brigade_create in
        # instaweb_context.cc) and the httpd util_filter API; it is no longer
        # for memcached. Declared here because apache_apr no longer pulls it.
        "@aprutil",
    ],
)

# ApacheConfig and the Apache directive table, without httpd: no httpd or APR
# header is included, so this builds on every platform.  The module
# (apache_core, mod_instaweb.cc) and the offline config linter
# (//pagespeed/tools/cli) both depend on it, so each source is compiled into
# exactly one target and the two read the same option and directive tables.
cc_library(
    name = "apache_config",
    srcs = [
        "apache_config.cc",
        "apache_directive_table.cc",
    ],
    hdrs = [
        "apache_config.h",
        "apache_directive_table.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//net/instaweb:net_instaweb_lib",
        "//net/instaweb/rewriter:rewriter_core",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/system:daemon_reader",
        "//pagespeed/system:system_rewrite_options",
    ],
)

# Full Apache library including mod_instaweb.cc (Apache module entry point).
# This includes a static ApacheProcessContext that initializes the module.
# For tests, use :apache_core instead to avoid ProcessContext conflicts.
# Linux-only, like apache_core: needs the host's Apache httpd headers.
cc_library(
    name = "apache",
    target_compatible_with = ["@platforms//os:linux"],
    srcs = [
        "mod_instaweb.cc",
    ],
    copts = [
        "-I/usr/include/apache2/",
    ] + select({
        "//bazel:linux_arm64": [
            "-Ithird_party/aprutil/gen/arch/linux/arm64/include/",
            "-Ithird_party/apr/gen/arch/linux/arm64/include/",
        ],
        "//conditions:default": [
            "-Ithird_party/aprutil/gen/arch/linux/x64/include/",
            "-Ithird_party/apr/gen/arch/linux/x64/include/",
        ],
    }),
    alwayslink = True,
    visibility = ["//visibility:public"],
    deps = [
        ":apache_core",
        "//pagespeed/system:daemon_html_path_rules",
        "//pagespeed/system:file_owner",
    ],
)
