# Path rules fuzz corpus

Seed inputs for `//pagespeed/system:daemon_html_path_rules_fuzz`, the
memory-safety harness for the `DaemonHtmlCachePolicy` parser and matcher. An
input is a stored rule line, a newline, then a request path.

- `seeds/valid-*` -- rule lines that parse.
- `seeds/error-*` -- rule lines the parser refuses: an unknown key, a key not
  available yet, a query or an encoded byte in the pattern, an odd number of
  words.

Replay (deterministic, no sanitizer needed):

    bazel test //test/pagespeed/system:daemon_html_path_rules_fuzz_replay_test

Replay under AddressSanitizer:

    bazel run --config=clang-asan -c opt //pagespeed/system:daemon_html_path_rules_fuzz -- \
        tools/path-rules-corpus/seeds/*

Coverage-guided run (the nightly fuzz workflow does this with a time budget):
build with `--copt=-DDAEMON_HTML_PATH_RULES_LIBFUZZER
--copt=-fsanitize=fuzzer-no-link --linkopt=-fsanitize=fuzzer` and pass a
corpus directory seeded from `seeds/`.
