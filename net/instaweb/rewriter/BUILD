load("@protobuf//bazel:cc_proto_library.bzl", "cc_proto_library")
load("@rules_cc//cc:defs.bzl", "cc_library")
load("@rules_proto//proto:defs.bzl", "proto_library")
load("//pagespeed/kernel/http:url_backend.bzl", "URL_BACKEND_NO_MATCH")

licenses(["notice"])  # Apache 2

# Pre-compiled JS embedded as C++ string constants live in generated/.
# Source JS: *.js in this directory.  To regenerate: tools/regenerate-rewriter-js.sh
#
# The verify_generated_js genrule hashes the source JS on every build and
# compares against the recorded hash in generated/.source-hash.  If a source
# file changes without regenerating, the build fails with a clear message.

_JS_SOURCES = [
    "add_instrumentation.js",
    "client_domain_rewriter.js",
    "critical_css_beacon.js",
    "critical_css_loader.js",
    "critical_images_beacon.js",
    "dedup_inlined_images.js",
    "defer_iframe.js",
    "delay_images.js",
    "delay_images_inline.js",
    "deterministic.js",
    "extended_instrumentation.js",
    "js_defer.js",
    "lazyload_images.js",
    "local_storage_cache.js",
    "responsive_js.js",
]

# Build tooling whose changes alter the generated output: hashed into
# generated/.source-hash after the sources, in this order, by
# tools/regenerate-rewriter-js.sh.
_JS_TOOLING = [
    "//tools/js:build-rewriter-js.mjs",
    "//tools/js:package-lock.json",
    "//tools:regenerate-rewriter-js.sh",
]

genrule(
    name = "verify_generated_js",
    srcs = _JS_SOURCES + _JS_TOOLING + [
        "//net/instaweb/js:js_utils.js",
        "//net/instaweb/js:client_compat.js",
        "generated/.source-hash",
    ],
    outs = ["generated_js_verified.stamp"],
    # Bazel runs genrule commands via bash on all platforms (including Windows
    # via MSYS2/Git Bash).  MSYS2 ships sha256sum; macOS ships shasum instead.
    cmd = select({
        "@platforms//os:macos": (
            "ACTUAL=$$(cat " +
            " ".join(["$(execpath %s)" % f for f in _JS_SOURCES]) +
            " $(execpath //net/instaweb/js:js_utils.js)" +
            " $(execpath //net/instaweb/js:client_compat.js) " +
            " ".join(["$(execpath %s)" % f for f in _JS_TOOLING]) +
            " | shasum -a 256 | cut -d' ' -f1) && " +
            "EXPECTED=$$(cat $(execpath generated/.source-hash) | tr -d '[:space:]') && " +
            "if [ \"$$ACTUAL\" != \"$$EXPECTED\" ]; then " +
            "echo '\\nERROR: Source JS changed but generated/ is stale.\\n" +
            "Run: tools/regenerate-rewriter-js.sh\\n' >&2; exit 1; fi && " +
            "echo ok > $@"
        ),
        "//conditions:default": (
            "ACTUAL=$$(cat " +
            " ".join(["$(execpath %s)" % f for f in _JS_SOURCES]) +
            " $(execpath //net/instaweb/js:js_utils.js)" +
            " $(execpath //net/instaweb/js:client_compat.js) " +
            " ".join(["$(execpath %s)" % f for f in _JS_TOOLING]) +
            " | sha256sum | cut -d' ' -f1) && " +
            "EXPECTED=$$(cat $(execpath generated/.source-hash) | tr -d '[:space:]') && " +
            "if [ \"$$ACTUAL\" != \"$$EXPECTED\" ]; then " +
            "echo '\\nERROR: Source JS changed but generated/ is stale.\\n" +
            "Run: tools/regenerate-rewriter-js.sh\\n' >&2; exit 1; fi && " +
            "echo ok > $@"
        ),
    }),
)

genrule(
    name = "csp_directive_gperf",
    srcs = ["csp_directive.gperf"],
    outs = ["csp_directive.gp.cc"],
    cmd = ("gperf -m10 $< > $@"),
)

genrule(
    name = "rewrite_filter_names_gperf",
    srcs = ["rewrite_filter_names.gperf"],
    outs = ["rewrite_filter_names.gp.cc"],
    cmd = ("gperf -m10 $< > $@"),
)

proto_library(
    name = "rewriter_protos",
    srcs = [
        "cached_result.proto",
        "critical_images.proto",
        "critical_keys.proto",
        "dependencies.proto",
        "flush_early.proto",
        "input_info.proto",
        "rendered_image.proto",
        "static_asset_config.proto",
    ],
    visibility = ["//visibility:public"],
    deps = [
        "//net/instaweb/spriter:spriter_protos",
        "//pagespeed/kernel/http:http_proto",
    ],
)

cc_proto_library(
    name = "rewriter_protos_cc",
    deps = [
        ":rewriter_protos",
    ],
)

cc_library(
    name = "html_minifier_main_lib",
    srcs = [
        "html_minifier_main.cc",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":rewriter",
    ],
)

cc_library(
    name = "rewriter_core",
    srcs = [
        "cacheable_resource_base.cc",
        "common_filter.cc",
        # css_outline_filter.cc and js_outline_filter.cc are here because
        # rewrite_driver.cc uses CssOutlineFilter::kFilterId and
        # JsOutlineFilter::kFilterId constants.
        "css_outline_filter.cc",
        "js_outline_filter.cc",
        "config/measurement_proxy_rewrite_options_manager.cc",
        "config/rewrite_options_manager.cc",
        "critical_finder_support_util.cc",
        "critical_images_finder.cc",
        "critical_selector_finder.cc",
        "csp.cc",
        "css_resource_slot.cc",
        "css_tag_scanner.cc",
        "css_util.cc",
        "data_url_input_resource.cc",
        "dependency_tracker.cc",
        "device_properties.cc",
        "domain_lawyer.cc",
        "domain_rewrite_filter.cc",
        "downstream_cache_purger.cc",
        "downstream_caching_directives.cc",
        "experiment_matcher.cc",
        "experiment_util.cc",
        "expensive_operation_callback.cc",
        "file_input_resource.cc",
        "file_load_mapping.cc",
        "file_load_policy.cc",
        "file_load_rule.cc",
        "google_font_service_input_resource.cc",
        "in_place_rewrite_context.cc",
        "integrity_pins.cc",
        "inline_attribute_slot.cc",
        "inline_output_resource.cc",
        "inline_resource_slot.cc",
        "inline_rewrite_context.cc",
        "inline_style_util.cc",
        "input_info_utils.cc",
        "named_lock_schedule_rewrite_controller.cc",
        "option_context.cc",
        "output_resource.cc",
        "page_work_budget.cc",
        "property_cache_util.cc",
        "request_properties.cc",
        "resource.cc",
        "resource_combiner.cc",
        "resource_fetch.cc",
        "resource_namer.cc",
        "resource_slot.cc",
        "resource_tag_scanner.cc",
        "rewrite_context.cc",
        "rewrite_driver.cc",
        "rewrite_driver_factory.cc",
        "rewrite_driver_pool.cc",
        "rewrite_filter.cc",
        "rewrite_gflags.cc",
        "rewrite_options.cc",
        "rewrite_stats.cc",
        "hydration_signals.cc",
        "scan_filter.cc",
        "schedule_rewrite_callback.cc",
        "script_tag_scanner.cc",
        "served_savings.cc",
        "server_context.cc",
        "single_rewrite_context.cc",
        "srcset_slot.cc",
        "static_asset_manager.cc",
        "url_input_resource.cc",
        "url_left_trim_filter.cc",
        "url_namer.cc",
        "url_partnership.cc",
        "usage_data_reporter.cc",
        "work_bound_expensive_operation_controller.cc",
        ":csp_directive_gperf",
        ":rewrite_filter_names_gperf",
    ],
    textual_hdrs = [
        "rewrite_options_properties.inc",
    ],
    hdrs = [
        "config/measurement_proxy_rewrite_options_manager.h",
        "config/rewrite_options_manager.h",
        "public/add_head_filter.h",
        "public/add_ids_filter.h",
        "public/add_instrumentation_filter.h",
        "public/agent_optimize_vary_filter.h",
        "public/association_transformer.h",
        "public/base_tag_filter.h",
        "public/beacon_cohorts.h",
        "public/beacon_critical_images_finder.h",
        "public/cache_extender.h",
        "public/cacheable_resource_base.h",
        "public/collect_dependencies_filter.h",
        "public/common_filter.h",
        "public/critical_css_beacon_filter.h",
        "public/critical_finder_support_util.h",
        "public/critical_images_beacon_filter.h",
        "public/critical_images_finder.h",
        "public/critical_selector_filter.h",
        "public/critical_selector_finder.h",
        "public/csp.h",
        "public/csp_directive.h",
        "public/css_absolutify.h",
        "public/css_combine_filter.h",
        "public/css_filter.h",
        "public/css_flatten_imports_context.h",
        "public/css_hierarchy.h",
        "public/css_image_rewriter.h",
        "public/css_inline_filter.h",
        "public/css_inline_import_to_link_filter.h",
        "public/css_minify.h",
        "public/css_move_to_head_filter.h",
        "public/css_outline_filter.h",
        "public/css_resource_slot.h",
        "public/css_summarizer_base.h",
        "public/css_tag_scanner.h",
        "public/css_url_counter.h",
        "public/css_url_encoder.h",
        "public/css_url_extractor.h",
        "public/css_util.h",
        "public/data_url_input_resource.h",
        "public/debug_filter.h",
        "public/decode_rewritten_urls_filter.h",
        "public/dedup_inlined_images_filter.h",
        "public/defer_iframe_filter.h",
        "public/delay_images_filter.h",
        "public/dependency_tracker.h",
        "public/deterministic_js_filter.h",
        "public/device_properties.h",
        "public/dom_stats_filter.h",
        "public/domain_lawyer.h",
        "public/domain_rewrite_filter.h",
        "public/downstream_cache_purger.h",
        "public/downstream_caching_directives.h",
        "public/experiment_matcher.h",
        "public/experiment_util.h",
        "public/expensive_operation_callback.h",
        "public/fake_filter.h",
        "public/integrity_pins.h",
        "public/file_input_resource.h",
        "public/file_load_mapping.h",
        "public/file_load_policy.h",
        "public/file_load_rule.h",
        "public/fix_reflow_filter.h",
        "public/flush_html_filter.h",
        "public/google_font_css_inline_filter.h",
        "public/google_font_service_input_resource.h",
        "public/handle_noscript_redirect_filter.h",
        "public/html_vary_filter.h",
        "public/image.h",
        "public/image_combine_filter.h",
        "public/image_hints_filter.h",
        "public/image_data_lookup.h",
        "public/image_rewrite_filter.h",
        "public/image_url_encoder.h",
        "public/in_place_rewrite_context.h",
        "public/inline_attribute_slot.h",
        "public/inline_output_resource.h",
        "public/inline_resource_slot.h",
        "public/inline_rewrite_context.h",
        "public/inline_style_util.h",
        "public/input_info_utils.h",
        "public/insert_amp_link_filter.h",
        "public/insert_dns_prefetch_filter.h",
        "public/insert_speculation_rules_filter.h",
        "public/javascript_code_block.h",
        "public/javascript_filter.h",
        "public/javascript_library_identification.h",
        "public/js_combine_filter.h",
        "public/js_defer_disabled_filter.h",
        "public/js_disable_filter.h",
        "public/js_inline_filter.h",
        "public/js_outline_filter.h",
        "public/js_replacer.h",
        "public/lazyload_images_filter.h",
        "public/make_show_ads_async_filter.h",
        "public/measurement_proxy_url_namer.h",
        "public/meta_tag_filter.h",
        "public/named_lock_schedule_rewrite_controller.h",
        "public/option_context.h",
        "public/output_resource.h",
        "public/output_resource_kind.h",
        "public/page_work_budget.h",
        "public/pedantic_filter.h",
        "public/prioritize_critical_images_filter.h",
        "public/process_context.h",
        "public/property_cache_util.h",
        "public/push_preload_filter.h",
        "public/redirect_on_size_limit_filter.h",
        "public/request_properties.h",
        "public/resource.h",
        "public/resource_combiner.h",
        "public/resource_fetch.h",
        "public/resource_namer.h",
        "public/resource_slot.h",
        "public/resource_tag_scanner.h",
        "public/responsive_image_filter.h",
        "public/rewrite_context.h",
        "public/rewrite_driver.h",
        "public/rewrite_driver_factory.h",
        "public/rewrite_driver_pool.h",
        "public/rewrite_filter.h",
        "public/rewrite_gflags.h",
        "public/rewrite_options.h",
        "public/rewrite_query.h",
        "public/rewrite_result.h",
        "public/rewrite_stats.h",
        "public/hydration_signals.h",
        "public/scan_filter.h",
        "public/schedule_rewrite_callback.h",
        "public/served_savings.h",
        "public/script_tag_scanner.h",
        "public/sequence_bound_callback.h",
        "public/server_context.h",
        "public/simple_text_filter.h",
        "public/single_rewrite_context.h",
        "public/srcset_slot.h",
        "public/static_asset_manager.h",
        "public/strip_scripts_filter.h",
        "public/strip_subresource_hints_filter.h",
        "public/support_noscript_filter.h",
        "public/url_input_resource.h",
        "public/url_left_trim_filter.h",
        "public/url_namer.h",
        "public/url_partnership.h",
        "public/usage_data_reporter.h",
        "public/webp_optimizer.h",
        "public/work_bound_expensive_operation_controller.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":domain_lawyer_host",
        ":refused_base_policy",
        ":rewriter_protos_cc",
        "//net/instaweb:net_instaweb_lib",
        "//net/instaweb/http",
        "//net/instaweb/util",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/cache",
        "//pagespeed/kernel/http:compressed_body",
        "//pagespeed/kernel/http:url_spellings",
        "//pagespeed/kernel/packs:signature_format",
        "//pagespeed/kernel/util:integrity_pin_table",
        # rewrite_options.cc checks each DaemonHtmlCachePolicy line as it
        # reads it (a pure parser, no engine).
        "//pagespeed/system:daemon_html_path_rules",
        "//third_party/css_parser",
        # option_context.cc signs the canonical option-context payload with
        # SHA-256.  Unconditional by design: the SHA1Signature path compiles
        # out under ENABLE_URL_SIGNATURES=0 and returns zeros, which would
        # collapse every option context into one.
        "@boringssl//:crypto",
        # rewrite_gflags.cc defines and reads absl flags.
        "@com_google_absl//absl/flags:flag",
        "@com_google_absl//absl/flags:parse",
    ],
)

# What a <base> the URL parser refuses means for the page's base URL
# (public/refused_base_policy.h); it depends on the URL parser the build uses.
cc_library(
    name = "refused_base_policy",
    srcs = select(
        {
            "//pagespeed/kernel/http:url_backend_ada": ["refused_base_policy_ada.cc"],
            "//pagespeed/kernel/http:url_backend_gurl": ["refused_base_policy_gurl.cc"],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
    hdrs = ["public/refused_base_policy.h"],
    visibility = ["//visibility:public"],
)

# How DomainLawyer writes a configured host so that it compares equal to a
# URL's host (public/domain_lawyer_host.h); it depends on the URL parser the
# build uses (//pagespeed/kernel/http:url_backend).
cc_library(
    name = "domain_lawyer_host",
    srcs = select(
        {
            "//pagespeed/kernel/http:url_backend_ada": ["domain_lawyer_host_ada.cc"],
            "//pagespeed/kernel/http:url_backend_gurl": ["domain_lawyer_host_gurl.cc"],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
    hdrs = ["public/domain_lawyer_host.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
    ] + select(
        {
            "//pagespeed/kernel/http:url_backend_ada": [
                "//pagespeed/kernel/http:configured_host_ada",
            ],
            "//pagespeed/kernel/http:url_backend_gurl": [],
        },
        no_match_error = URL_BACKEND_NO_MATCH,
    ),
)

# The rule_packs filter on a RewriteDriver: the PackHost over the driver, the
# per-document filter, and the per-process provider interface the server
# implements (pagespeed/system: RulePackStore).
cc_library(
    name = "rule_packs",
    srcs = ["rule_pack_host.cc"],
    hdrs = [
        "public/rule_pack_host.h",
        "public/rule_pack_provider.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":rewriter_core",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/html",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/packs:decision",
        "//pagespeed/kernel/packs:kind_registry",
        "//pagespeed/kernel/packs:pack",
        "//pagespeed/kernel/packs:pack_host",
        "//pagespeed/kernel/packs:pack_overlap",
        "//pagespeed/kernel/packs:rule_kind",
        "//pagespeed/kernel/packs:rule_pack_filter",
        "//pagespeed/kernel/packs:signature_format",
        "@com_google_absl//absl/strings",
    ],
)

cc_library(
    name = "rewriter",
    srcs = [
        "add_head_filter.cc",
        "add_ids_filter.cc",
        "add_instrumentation_filter.cc",
        "agent_optimize_vary_filter.cc",
        "association_transformer.cc",
        "base_tag_filter.cc",
        "beacon_critical_images_finder.cc",
        "cache_extender.cc",
        "collect_dependencies_filter.cc",
        "critical_css_beacon_filter.cc",
        "critical_images_beacon_filter.cc",
        "critical_selector_filter.cc",
        "css_absolutify.cc",
        "css_combine_filter.cc",
        "css_filter.cc",
        "css_hierarchy.cc",
        "css_image_rewriter.cc",
        "css_inline_filter.cc",
        "css_inline_import_to_link_filter.cc",
        "css_minify.cc",
        "css_move_to_head_filter.cc",
        "css_summarizer_base.cc",
        "css_url_counter.cc",
        "css_url_encoder.cc",
        "css_url_extractor.cc",
        "debug_filter.cc",
        "decode_rewritten_urls_filter.cc",
        "dedup_inlined_images_filter.cc",
        "defer_iframe_filter.cc",
        "delay_images_filter.cc",
        "deterministic_js_filter.cc",
        "dom_stats_filter.cc",
        "fake_filter.cc",
        "fix_reflow_filter.cc",
        "flush_html_filter.cc",
        "google_font_css_inline_filter.cc",
        "handle_noscript_redirect_filter.cc",
        "html_vary_filter.cc",
        "image.cc",
        "image_combine_filter.cc",
        "image_hints_filter.cc",
        "image_rewrite_filter.cc",
        "image_url_encoder.cc",
        "insert_amp_link_filter.cc",
        "insert_dns_prefetch_filter.cc",
        "insert_speculation_rules_filter.cc",
        "javascript_code_block.cc",
        "javascript_filter.cc",
        "javascript_library_identification.cc",
        "js_combine_filter.cc",
        "js_defer_disabled_filter.cc",
        "js_disable_filter.cc",
        "js_inline_filter.cc",
        "js_replacer.cc",
        "lazyload_images_filter.cc",
        "make_show_ads_async_filter.cc",
        "measurement_proxy_url_namer.cc",
        "meta_tag_filter.cc",
        "pedantic_filter.cc",
        "prioritize_critical_images_filter.cc",
        "process_context.cc",
        "push_preload_filter.cc",
        "redirect_on_size_limit_filter.cc",
        "resource_tag_scanner.cc",
        "responsive_image_filter.cc",
        "rewrite_driver_filter_init.cc",
        "rewrite_query.cc",
        "simple_text_filter.cc",
        "strip_scripts_filter.cc",
        "strip_subresource_hints_filter.cc",
        "support_noscript_filter.cc",
        "webp_optimizer.cc",
        "generated/add_instrumentation.cc",
        "generated/add_instrumentation_opt.cc",
        "generated/client_domain_rewriter.cc",
        "generated/client_domain_rewriter_opt.cc",
        "generated/critical_css_beacon.cc",
        "generated/critical_css_beacon_opt.cc",
        "generated/critical_css_loader.cc",
        "generated/critical_css_loader_opt.cc",
        "generated/critical_images_beacon.cc",
        "generated/critical_images_beacon_opt.cc",
        "generated/dedup_inlined_images.cc",
        "generated/dedup_inlined_images_opt.cc",
        "generated/defer_iframe.cc",
        "generated/defer_iframe_opt.cc",
        "generated/delay_images.cc",
        "generated/delay_images_inline.cc",
        "generated/delay_images_inline_opt.cc",
        "generated/delay_images_opt.cc",
        "generated/deterministic.cc",
        "generated/deterministic_opt.cc",
        "generated/extended_instrumentation.cc",
        "generated/extended_instrumentation_opt.cc",
        "generated/js_defer.cc",
        "generated/js_defer_opt.cc",
        "generated/lazyload_images.cc",
        "generated/lazyload_images_opt.cc",
        "generated/local_storage_cache.cc",
        "generated/local_storage_cache_opt.cc",
        "generated/responsive_js.cc",
        "generated/responsive_js_opt.cc",
    ],
    alwayslink = True,
    # Stamp dependency ensures source JS hasn't changed without regenerating.
    data = [":verify_generated_js"],
    visibility = ["//visibility:public"],
    deps = [
        ":rewriter_core",
        ":rule_packs",
        "//net/instaweb/spriter",
        "//pagespeed/kernel/image",
        "//pagespeed/kernel/js",
        "//pagespeed/opt/ads",
        "//third_party/css_parser",
    ],
)

# The rewriter sources, for the test that keeps every writer of CSS into the
# page on the prepared path (//test/net/instaweb/rewriter:inline_style_writers_test).
filegroup(
    name = "inline_style_writer_lint_sources",
    srcs = glob([
        "*.cc",
        "public/*.h",
    ]),
    visibility = ["//test/net/instaweb/rewriter:__pkg__"],
)
