load("//bazel:pagespeed_test.bzl", "pagespeed_cc_test")

licenses(["notice"])  # Apache 2

# Tests for the nginx-free pieces of the nginx port glue. The nginx-dependent
# glue (NgxBaseFetch etc.) has no standalone unit tests; it is covered by the
# nginx system test suite (test/system/run_nginx_tests.sh).
pagespeed_cc_test(
    name = "ngx_segment_buffer_test",
    srcs = ["ngx_segment_buffer_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_segment_buffer",
    ],
)

# The Cache-Control the module writes on rewritten HTML keeps the operator's
# and the origin's private and no-store; a pure function, tested standalone.
pagespeed_cc_test(
    name = "ngx_cache_control_merge_test",
    srcs = ["ngx_cache_control_merge_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_cache_control_merge",
    ],
)

# The weak If-None-Match comparison the module answers its own resources'
# conditionals with -- a pure function over StringPiece, tested standalone.
pagespeed_cc_test(
    name = "ngx_etag_match_test",
    srcs = ["ngx_etag_match_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_etag_match",
    ],
)

# How long a stopping worker process waits for the module's open requests.
pagespeed_cc_test(
    name = "ngx_worker_hold_test",
    srcs = ["ngx_worker_hold_test.cc"],
    shard_count = 1,
    deps = ["//pagespeed/nginx:ngx_worker_hold"],
)

# The native fetcher's body accounting: a body shorter or longer than its
# announced content-length is not a complete response; close-delimited
# bodies keep completing at close.
pagespeed_cc_test(
    name = "ngx_fetch_body_test",
    srcs = ["ngx_fetch_body_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http:fetch_limits",
        "//pagespeed/nginx:ngx_fetch_body",
    ],
)

# Source pins: what the native fetcher records as the original content
# length (the response's Content-Length header, before any decoding; nothing
# for a response without one) and the marker it puts in every User-Agent.
pagespeed_cc_test(
    name = "ngx_fetch_original_length_pin_test",
    srcs = ["ngx_fetch_original_length_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Loading a spooled request body: bounded in size, read errors and failed
# allocations reported rather than written through.
pagespeed_cc_test(
    name = "ngx_request_body_test",
    srcs = ["ngx_request_body_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_request_body",
    ],
)

# The automatic gzip setup's rollback record across configuration cycles:
# a reload never writes into an earlier cycle's configuration, and a
# rollback in one cycle does not disable the next.
pagespeed_cc_test(
    name = "ngx_gzip_rollback_test",
    srcs = ["ngx_gzip_rollback_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/nginx:ngx_gzip_rollback",
    ],
)

# Which caching headers the module keeps: ModifyCachingHeaders off keeps a
# page's own headers, while a .pagespeed. resource always gets the module's.
pagespeed_cc_test(
    name = "ngx_caching_header_policy_test",
    srcs = ["ngx_caching_header_policy_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/nginx:ngx_caching_header_policy",
    ],
)

# The admin-style handler path lookup: exact vs subtree, unconfigured never
# matches, and case-sensitive like the nginx `location` blocks that guard
# these paths.
pagespeed_cc_test(
    name = "ngx_admin_path_match_test",
    srcs = ["ngx_admin_path_match_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_admin_path_match",
    ],
)

# The module's own fetches present as a non-local client to access rules: the
# peer test, the relabel and restore of a connection's client address (on a
# stand-in connection), and a source pin that the module registers the
# relabel in the POST_READ phase.
pagespeed_cc_test(
    name = "ngx_self_fetch_label_test",
    srcs = ["ngx_self_fetch_label_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_self_fetch_label",
        "//pagespeed/system",
    ],
)

# The static asset name lookup: both readings of the request path must agree
# and name a file directly under the static asset prefix.
pagespeed_cc_test(
    name = "ngx_static_asset_path_test",
    srcs = ["ngx_static_asset_path_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_static_asset_path",
    ],
)

# The in-place URL agreement (//pagespeed/system:inplace_url_agreement,
# tested in //test/pagespeed/system:inplace_url_agreement_test): a source pin
# that the in-place branch consults it with the server's URI and the module's
# path (the port cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_inplace_url_agreement_test",
    srcs = ["ngx_inplace_url_agreement_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pin for the nginx entity tag strip: both phase registrations and
# the cached-pointer clearing (nginx cannot be linked into a test).
pagespeed_cc_test(
    name = "ngx_module_entity_tags_pin_test",
    srcs = ["ngx_module_entity_tags_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# In-place removal from an nginx list, on structs laid out like ngx_list_t.
pagespeed_cc_test(
    name = "ngx_list_filter_test",
    srcs = ["ngx_list_filter_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/nginx:ngx_list_filter",
    ],
)

# The daemon record completion queue, caps, drop counter and open-attempt
# latch -- the nginx-free half of the daemon record arm, tested standalone.
pagespeed_cc_test(
    name = "ngx_daemon_record_completion_test",
    srcs = ["ngx_daemon_record_completion_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/thread",
        "//pagespeed/kernel/util:util",
        "//pagespeed/nginx:ngx_daemon_record_completion",
        "//pagespeed/system:daemon_adapter",
        "//pagespeed/system:ipro_recorder",
    ],
)

# The nginx-free half of the HTML cache adapter: the posted commits, the
# request facts, the store's origin view and the Markdown header classes.
pagespeed_cc_test(
    name = "ngx_daemon_html_test",
    srcs = ["ngx_daemon_html_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/thread",
        "//pagespeed/kernel/util:util",
        "//pagespeed/nginx:ngx_daemon_html",
        "//pagespeed/nginx:ngx_daemon_record_completion",
        "//pagespeed/system:module_entity_tags",
    ],
)

# Source pin: the Web Bot Auth counter file is mapped through the shared
# path-aware function, a replaced mapping is left mapped, and the file's
# owner is set only when it was mapped (the port cannot be linked into a
# test; see above).
pagespeed_cc_test(
    name = "ngx_webbotauth_counter_map_pin_test",
    srcs = ["ngx_webbotauth_counter_map_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
        "//pagespeed/nginx:ngx_webbotauth_handler_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# The Web Bot Auth conformance vectors through the nginx adapter's header
# view, on structs laid out like nginx's header list.
pagespeed_cc_test(
    name = "ngx_webbotauth_conformance_test",
    srcs = ["ngx_webbotauth_conformance_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/nginx:ngx_webbotauth_header_view",
        "//pagespeed/system:webbotauth_service",
        "//test/pagespeed/system:webbotauth_conformance",
    ],
)

# The HTML cache's agent class on nginx: the verifier's verdicts and the
# shared vectors through the nginx-free half, and where the module computes
# and keeps the class, pinned by reading its source.
pagespeed_cc_test(
    name = "ngx_daemon_html_agent_class_test",
    srcs = ["ngx_daemon_html_agent_class_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
        "//pagespeed/nginx:ngx_webbotauth_handler_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/webbotauth:webbotauth_core",
        "//pagespeed/nginx:ngx_daemon_html",
        "//pagespeed/system:daemon_html_agent_class",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/http:agent_vectors",
    ],
)

# The composed response of the daemon serve arm -- the nginx-free half of
# that arm, tested standalone.
pagespeed_cc_test(
    name = "ngx_daemon_serve_emit_test",
    srcs = ["ngx_daemon_serve_emit_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http",
        "//pagespeed/nginx:ngx_daemon_serve_emit",
        "//pagespeed/system:daemon_serve_arm",
    ],
)

# The gzip_types matching rules for the serve arm's compressibility
# predicate -- parameters ignored, trailing blanks trimmed,
# case-insensitive, text/html implied.
pagespeed_cc_test(
    name = "ngx_gzip_type_match_test",
    srcs = ["ngx_gzip_type_match_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/nginx:ngx_gzip_type_match",
    ],
)

# The serve path's posted notifications: the closure sends exactly one
# notification through the real shared functions against the stub daemon
# library, a cancelled one sends nothing, and it owns its strings.
pagespeed_cc_test(
    name = "ngx_daemon_serve_notify_test",
    srcs = ["ngx_daemon_serve_notify_test.cc"],
    data = ["//test/pagespeed/system:libdaemon_stub.so"],
    shard_count = 1,
    target_compatible_with = ["@platforms//os:linux"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/thread",
        "//pagespeed/kernel/util:util",
        "//pagespeed/nginx:ngx_daemon_record_completion",
        "//pagespeed/nginx:ngx_daemon_serve_notify",
        "//pagespeed/system:daemon_serve_arm",
    ],
)

# Source pin for the two daemon path options: the options are parsed and
# stored but not acted on, so there is no behaviour to execute -- and no
# linkable unit test for the parsing either, because linking
# //pagespeed/nginx:nginx_pagespeed pulls in undefined ngx_* symbols (nginx
# is a headers-only library in this build graph). The test reads the nginx,
# Apache and IIS registrations as text and pins that they agree; see the
# test for why.
pagespeed_cc_test(
    name = "ngx_daemon_options_pin_test",
    srcs = ["ngx_daemon_options_pin_test.cc"],
    data = [
        "//pagespeed/apache:apache_sources",
        "//pagespeed/iis:iis_rewrite_options_src",
        "//pagespeed/nginx:ngx_rewrite_options_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pin for the rule_packs options: registered once in RewriteOptions,
# and the nginx options class must leave both names to it (nginx cannot be
# linked into a unit test; see above).
pagespeed_cc_test(
    name = "ngx_rule_pack_options_pin_test",
    srcs = ["ngx_rule_pack_options_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_rewrite_options_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pin for the in-place recorder seam: the retype is behaviour-free, so
# there is nothing to execute, and the port cannot be linked into a test (see
# above). The test reads the nginx sources and pins that the recorder is
# built through the shared gate and held by its interface; see the test.
pagespeed_cc_test(
    name = "ngx_daemon_seam_test",
    srcs = ["ngx_daemon_seam_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
        "//pagespeed/nginx:ngx_pagespeed_src",
        "//pagespeed/system:system_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for how response headers are copied into nginx (the port
# cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_response_header_copy_pin_test",
    srcs = ["ngx_response_header_copy_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for nginx fetcher teardown and allocation invariants (the port
# cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_teardown_pin_test",
    srcs = ["ngx_teardown_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for the zero-copy HTTP/2 stall handling (the port
# cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_zerocopy_stall_pin_test",
    srcs = ["ngx_zerocopy_stall_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for the admin POST request-body handoff: the body post handler
# must finish the request with a definite result, and the content phase must
# not arm the body read twice (the port cannot be linked into a test; see
# above).
pagespeed_cc_test(
    name = "ngx_admin_post_pin_test",
    srcs = ["ngx_admin_post_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for three request-path behaviours (the port cannot be linked
# into a test; see above): an admin POST refused before its shared handler
# ran must complete the base fetch created for it, a request whose
# script-variable option value is rejected must free its option copies and
# be served without optimization, and the messages handler's status and
# Allow header must reach the client.
pagespeed_cc_test(
    name = "ngx_admin_options_messages_pin_test",
    srcs = ["ngx_admin_options_messages_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for the request-body discard before module-answered responses
# (the port cannot be linked into a test; see above). nginx requires a
# content handler that does not use the request body to discard it before
# sending its own response; the test pins that every path where the module
# answers the request itself discards before its header send, and that the
# discard is skipped where the request is left to the server's own handler.
pagespeed_cc_test(
    name = "ngx_request_body_discard_pin_test",
    srcs = ["ngx_request_body_discard_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins: the HTML cache's front-controller handling and its nginx
# version floor (the port cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_daemon_html_front_controller_pin_test",
    srcs = ["ngx_daemon_html_front_controller_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins: the nginx request headers carry the request method, and the
# proxy branch serves GET and HEAD only.
pagespeed_cc_test(
    name = "ngx_cache_method_pin_test",
    srcs = ["ngx_cache_method_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pin: a request under a location with pagespeed settings of its own
# takes the server's current purges and flushes (the port cannot be linked
# into a test; see above).
pagespeed_cc_test(
    name = "ngx_location_purge_pin_test",
    srcs = ["ngx_location_purge_pin_test.cc"],
    data = [
        "//pagespeed/nginx:ngx_pagespeed_src",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for the optimization thread counts: the factory defers
# resolution and reports worker_processes, and ps_init_module resolves (the
# port cannot be linked into a test; see above).
pagespeed_cc_test(
    name = "ngx_thread_counts_pin_test",
    srcs = ["ngx_thread_counts_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pins for the request lifetime around the module's event callback
# (the port cannot be linked into a test; see above): the in-place decline
# leaves the posted requests to the callback, which runs them once it is done
# with the request, and the callback neither finalizes a request its upstream
# still owns nor ends one without holding the upstream's reference.
pagespeed_cc_test(
    name = "ngx_request_lifetime_pin_test",
    srcs = ["ngx_request_lifetime_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ],
)

# Source pin for a server block's cache keyspace (the port cannot be linked
# into a test; see above).
pagespeed_cc_test(
    name = "ngx_site_cache_fragment_pin_test",
    srcs = ["ngx_site_cache_fragment_pin_test.cc"],
    data = [
        "//pagespeed/nginx:nginx_sources",
    ],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)
