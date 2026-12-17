load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_benchmark",
)

licenses(["notice"])  # Apache 2

# The agent class's cost on the unknown (browser) path against an empty
# classifier, with the counter increments every such request pays; and the
# per-HTML-page cost of AgentClassCounters with shared-memory counters, alone
# and with several threads counting at once.
#   bazel run -c opt //benchmark/pagespeed/system:daemon_html_agent_class
pagespeed_cc_benchmark(
    name = "daemon_html_agent_class",
    srcs = ["daemon_html_agent_class_speed_test.cc"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/http:known_agent_table",
        "//pagespeed/kernel/sharedmem",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_agent_class",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)

# The per-HTML-page cost of the HTML cache latency histograms: two clock
# reads and a sample into shared-memory histograms (one, or two with
# per-virtual-host statistics).
#   bazel run -c opt //benchmark/pagespeed/system:daemon_html_latency
pagespeed_cc_benchmark(
    name = "daemon_html_latency",
    srcs = ["daemon_html_latency_speed_test.cc"],
    deps = [
        "//net/instaweb/rewriter",
        "//pagespeed/kernel/sharedmem",
        "//pagespeed/kernel/util",
        "//pagespeed/system:daemon_html_agent_class",
        "//test/pagespeed/kernel/base:kernel_test_util",
    ],
)
