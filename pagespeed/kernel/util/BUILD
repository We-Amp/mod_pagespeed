load("@rules_cc//cc:defs.bzl", "cc_library")

licenses(["notice"])  # Apache 2

cc_library(
    name = "util_re2",
    hdrs = ["re2.h"],
    deps = ["@re2//:re2"],
    visibility = ["//visibility:public"],
)

cc_library(
    name = "integrity_pin_table",
    srcs = ["integrity_pin_table.cc"],
    hdrs = ["integrity_pin_table.h"],
    visibility = ["//visibility:public"],
    deps = [
        "//pagespeed/kernel/base:pagespeed_base",
        "@boringssl//:crypto",
    ],
)

cc_library(
    name = "util",
    srcs = [
        "gflags.cc",
        "gzip_inflater.cc",
        "hashed_nonce_generator.cc",
        "input_file_nonce_generator.cc",
        "mem_lock.cc",
        "mem_lock_manager.cc",
        "mem_lock_state.cc",
        "nonce_generator.cc",
        "platform.cc",
        "simple_random.cc",
        "simple_stats.cc",
        "statistics_logger.cc",
        "threadsafe_lock_manager.cc",
        "url_escaper.cc",
        "url_multipart_encoder.cc",
        "url_segment_encoder.cc",
        "url_to_filename_encoder.cc",
    ],
    hdrs = [
        "categorized_refcount.h",
        "copy_on_write.h",
        "gflags.h",
        "gzip_inflater.h",
        "hashed_nonce_generator.h",
        "input_file_nonce_generator.h",
        "mem_lock.h",
        "mem_lock_manager.h",
        "mem_lock_state.h",
        "nonce_generator.h",
        "platform.h",
        "simple_random.h",
        "simple_stats.h",
        "statistics_logger.h",
        "threadsafe_lock_manager.h",
        "url_escaper.h",
        "url_multipart_encoder.h",
        "url_segment_encoder.h",
        "url_to_filename_encoder.h",
    ],
    visibility = ["//visibility:public"],
    deps = [
        ":util_re2",
        "//pagespeed/kernel/base:pagespeed_base",
        "//pagespeed/kernel/html",
        "//pagespeed/kernel/http",
        "//pagespeed/kernel/thread",
        "@com_google_absl//absl/flags:parse",
        "@zlib_ng//:zlib-ng",
    ],
)
