load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_test",
    "pagespeed_cc_test_library",
)

licenses(["notice"])  # Apache 2

pagespeed_cc_test_library(
    name = "http_test_base",
    srcs = [
        "user_agent_matcher_test_base.cc",
    ],
    hdrs = [
        "unknown_headers_field.h",
        "user_agent_matcher_test_base.h",
    ],
    deps = [
        "//pagespeed/kernel/http",
        "//test/pagespeed/kernel/base:kernel_test_util",
        "//test/pagespeed/kernel/util:util_test_base",
    ],
)

pagespeed_cc_test(
    name = "http",
    srcs = glob(
        ["*_test.cc"],
        exclude = [
            "ada_smoke_test.cc",
            "known_agent_table_test.cc",
            "url_corpus_checksum_test.cc",
        ],
    ),
    deps = [
        "//test/pagespeed/kernel/http:http_test_base",
    ],
)

# The shared known-agent vectors (test/system/daemon_html/agent_vectors.txt)
# for every port's unit tests.
pagespeed_cc_test_library(
    name = "agent_vectors",
    srcs = ["agent_vectors.cc"],
    hdrs = ["agent_vectors.h"],
    data = ["//test/system/daemon_html:agent_vectors.txt"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//test/pagespeed/kernel/base:pagespeed_gtest",
    ],
)

pagespeed_cc_test(
    name = "known_agent_table_test",
    srcs = ["known_agent_table_test.cc"],
    shard_count = 1,
    deps = [
        ":agent_vectors",
        "//pagespeed/kernel/http:known_agent_table",
    ],
)

# The shared URL corpus (also in pagespeed-optimizer, same bytes) and the
# module's googleurl reference column; tools/url-corpus/README.md.
pagespeed_cc_test(
    name = "url_corpus_checksum_test",
    srcs = ["url_corpus_checksum_test.cc"],
    data = glob(["testdata/url-corpus-v1*"]),
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@boringssl//:crypto",
    ],
)

# The ada URL parser as this tree builds it. GoogleUrl is a dependency only for
# running the same rows through it (see the test's header comment).
pagespeed_cc_test(
    name = "ada_smoke_test",
    srcs = ["ada_smoke_test.cc"],
    shard_count = 1,
    deps = [
        "//pagespeed/kernel/http",
        "@ada",
    ],
)
