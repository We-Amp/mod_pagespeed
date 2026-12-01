load(
    "//bazel:pagespeed_test.bzl",
    "pagespeed_cc_benchmark",
)

licenses(["notice"])  # Apache 2

# GoogleUrl's cost per operation on the parser the build selects:
#   bazel run -c opt //benchmark/pagespeed/kernel/http:google_url_speed_test
#   bazel run -c opt --//pagespeed/kernel/http:url_backend=ada \
#     //benchmark/pagespeed/kernel/http:google_url_speed_test
# GOOGLE_URL_SPEED_CORPUS names corpus files (':'-separated; a line is a URL,
# or a base and a reference separated by a tab); without it a built-in
# sample is used.
pagespeed_cc_benchmark(
    name = "google_url_speed_test",
    srcs = ["google_url_speed_test.cc"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/http:google_url",
    ],
)
