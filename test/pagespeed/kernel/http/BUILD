load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_test",
    "pagespeed_cc_test_library",
)
load(":url_backend_deps_test.bzl", "url_backend_deps_test")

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
            "google_url_test.cc",
            "known_agent_table_test.cc",
            "pagespeed_url_stability_test.cc",
            "url_corpus_checksum_test.cc",
            "url_corpus_test.cc",
        ],
    ),
    deps = [
        "//test/pagespeed/kernel/http:http_test_base",
    ],
)

# GoogleUrl on each URL parser: the test links both and runs every case on
# each (google_url_backend.h).
pagespeed_cc_test(
    name = "google_url_test",
    srcs = ["google_url_test.cc"],
    deps = [
        ":http_test_base",
        "//pagespeed/kernel/http:google_url",
        "//pagespeed/kernel/http:google_url_ada",
        "//pagespeed/kernel/http:google_url_backend",
        "//pagespeed/kernel/http:google_url_gurl",
    ],
)

# The default build links googleurl into GoogleUrl and never ada; with
# --//pagespeed/kernel/http:url_backend=ada it is the other way round.
url_backend_deps_test(
    name = "google_url_backend_deps_test",
    target = "//pagespeed/kernel/http:google_url",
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

# Reads the corpus and its googleurl reference for the tests below.
pagespeed_cc_test_library(
    name = "url_corpus_test_util",
    srcs = ["url_corpus_test_util.cc"],
    hdrs = ["url_corpus_test_util.h"],
    data = glob(["testdata/url-corpus-v1*"]),
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//test/pagespeed/kernel/base:pagespeed_gtest",
        "@boringssl//:crypto",
    ],
)

# Every corpus row through GoogleUrl on each URL parser, against that
# parser's expected answer.
pagespeed_cc_test(
    name = "url_corpus_test",
    srcs = ["url_corpus_test.cc"],
    shard_count = 1,
    deps = [
        ":url_corpus_test_util",
        "//pagespeed/kernel/http:google_url",
        "//pagespeed/kernel/http:google_url_ada",
        "//pagespeed/kernel/http:google_url_backend",
        "//pagespeed/kernel/http:google_url_gurl",
        "//pagespeed/kernel/http:url_difference_class",
    ],
)

# .pagespeed. URLs written by earlier releases still decode, on each URL
# parser (the test's header describes the data file and how it is written).
pagespeed_cc_test(
    name = "pagespeed_url_stability_test",
    srcs = ["pagespeed_url_stability_test.cc"],
    data = glob(["testdata/pagespeed-url-stability-v1*"]),
    shard_count = 1,
    deps = [
        ":url_corpus_test_util",
        "//pagespeed/kernel/http:google_url_ada",
        "//pagespeed/kernel/http:google_url_backend",
        "//pagespeed/kernel/http:google_url_gurl",
        "//test/net/instaweb/rewriter:test_base",
    ],
)
