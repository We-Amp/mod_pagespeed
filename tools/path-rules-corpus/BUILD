licenses(["notice"])  # Apache 2

# Seed inputs for the DaemonHtmlCachePolicy fuzz harness: rule lines that
# parse and lines the parser refuses, each followed by a request path.
# Replayed by //test/pagespeed/system:daemon_html_path_rules_fuzz_replay_test
# and used to seed the nightly coverage-guided run.
filegroup(
    name = "seeds",
    srcs = glob(["seeds/*"]),
    visibility = ["//visibility:public"],
)
