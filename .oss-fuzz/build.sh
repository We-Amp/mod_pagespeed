#!/bin/bash -eu
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# OSS-Fuzz build of the fuzz harnesses in this tree.
#
# google/oss-fuzz's projects/mod_pagespeed/build.sh runs this script in the
# OSS-Fuzz builder image. The environment there names the compiler and the
# flags of the build ($CC, $CXX, $CFLAGS, $CXXFLAGS: one sanitizer, one
# fuzzing engine), the engine's main() ($LIB_FUZZING_ENGINE) and the output
# directory ($OUT). To run it against a local checkout from a google/oss-fuzz
# clone:
#
#     python3 infra/helper.py build_fuzzers mod_pagespeed /path/to/this/tree
#     python3 infra/helper.py check_build mod_pagespeed
#
# Each harness is one source file with two build modes (see its header): a
# replay main() by default, LLVMFuzzerTestOneInput behind -D<NAME>_LIBFUZZER.
# The define goes in through --per_file_copt, so one Bazel invocation builds
# every harness, each linked against $LIB_FUZZING_ENGINE. The CSS, JS, URL
# and inline style text harnesses carry their seed corpus in the source
# (--dump_corpus on the replay binary); the other four read theirs from
# tools/*-corpus/seeds, and the GIF harness from the GIF test images. The URL
# harness is built in its invariant mode only: its differential mode reports
# the known differences between two URL parsers and runs in the nightly fuzz
# lane instead.

cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")/.."

# The builder's Bazelisk predates MODULE.bazel-only workspaces: without a
# WORKSPACE file it does not find .bazelversion and would run the newest
# Bazel. Name the version explicitly.
USE_BAZEL_VERSION="$(cat .bazelversion)"
export USE_BAZEL_VERSION

# label | name in $OUT | source path (a --per_file_copt regex) | defines | seeds
readonly HARNESSES=(
  "//pagespeed/kernel/html:html_fuzz|html_parse_fuzzer|pagespeed/kernel/html/html_fuzz[.]cc|HTML_PARSE_LIBFUZZER|dir:tools/html-parse-corpus/seeds"
  "//pagespeed/kernel/html:inline_style_text_fuzz|inline_style_text_fuzzer|pagespeed/kernel/html/inline_style_text_fuzz[.]cc|INLINE_STYLE_TEXT_LIBFUZZER|dump"
  "//pagespeed/kernel/image:gif_decode_fuzz|gif_decode_fuzzer|pagespeed/kernel/image/gif_decode_fuzz[.]cc|GIF_DECODE_LIBFUZZER|dir:test/pagespeed/kernel/image/testdata/gif"
  "//pagespeed/kernel/http:google_url_fuzz|google_url_fuzzer|pagespeed/kernel/http/google_url_fuzz[.]cc|GOOGLE_URL_LIBFUZZER|dump"
  "//pagespeed/kernel/js:js_minify_fuzz|js_minify_fuzzer|pagespeed/kernel/js/js_minify_fuzz[.]cc|JS_MINIFY_LIBFUZZER JS_MINIFY_FUZZ_SANITIZER_ONLY|dump"
  "//pagespeed/kernel/packs:pack_loader_fuzz|pack_loader_fuzzer|pagespeed/kernel/packs/pack_loader_fuzz[.]cc|PACK_LOADER_LIBFUZZER|dir:tools/pack-loader-corpus/seeds"
  "//pagespeed/kernel/packs:rule_pack_filter_fuzz|rule_pack_filter_fuzzer|pagespeed/kernel/packs/rule_pack_filter_fuzz[.]cc|RULE_PACK_FILTER_LIBFUZZER|dir:tools/rule-pack-filter-corpus/seeds"
  "//pagespeed/system:daemon_html_path_rules_fuzz|daemon_html_path_rules_fuzzer|pagespeed/system/daemon_html_path_rules_fuzz[.]cc|DAEMON_HTML_PATH_RULES_LIBFUZZER|dir:tools/path-rules-corpus/seeds"
  "//third_party/css_parser:parser_fuzz|css_parser_fuzzer|third_party/css_parser/src/webutil/css/parser_fuzz[.]cc|CSS_PARSER_LIBFUZZER|dump"
)

# bazel-bin path of a label: //a/b:c -> bazel-bin/a/b/c
bin_of() { local l="${1#//}"; echo "bazel-bin/${l/:/\/}"; }

# The flags every build here shares. OSS-Fuzz's compiler flags go to C and
# C++ compiles as they are, and on the link line too, so the driver links the
# sanitizer and coverage runtimes. Bazel links through the C driver, which
# adds no C++ library of its own and, for the parts of the sanitizer runtimes
# written for C++, needs to be told. -stdlib=libc++ stays on the link line
# with -static-libstdc++: the engine's main() is C++ and makes the driver add
# a standard library, and this keeps that OSS-Fuzz's libc++, static, instead
# of the system libstdc++ (two C++ runtimes in one binary and a catch no
# longer matches what was thrown).
flags=(--config=oss-fuzz -c opt "--action_env=CC=${CC}" "--action_env=CXX=${CXX}")
for f in ${CFLAGS}; do flags+=("--conlyopt=${f}"); done
for f in ${CXXFLAGS}; do flags+=("--cxxopt=${f}" "--linkopt=${f}"); done
flags+=(--linkopt=-static-libstdc++ --linkopt=-fsanitize-link-c++-runtime)

# 1. Replay binaries of the harnesses whose seed corpus is dumped from them.
replay=()
for h in "${HARNESSES[@]}"; do
  IFS='|' read -r label _ _ _ seeds <<<"${h}"
  [ "${seeds}" = dump ] && replay+=("${label}")
done
bazel build "${flags[@]}" -- "${replay[@]}"
for h in "${HARNESSES[@]}"; do
  IFS='|' read -r label name _ _ seeds <<<"${h}"
  [ "${seeds}" = dump ] || continue
  dir="$(mktemp -d)"
  # A sanitizer-built binary: no leak check at exit, and the coverage build's
  # profile goes nowhere.
  ASAN_OPTIONS=detect_leaks=0 LLVM_PROFILE_FILE=/dev/null \
    "$(bin_of "${label}")" "--dump_corpus=${dir}"
  [ -n "$(ls -A "${dir}")" ] || { echo "no seed corpus dumped for ${name}" >&2; exit 1; }
  rm -f "${OUT}/${name}_seed_corpus.zip"
  zip -j -q "${OUT}/${name}_seed_corpus.zip" "${dir}"/*
  rm -rf "${dir}"
done

# 2. The fuzzers: every harness in one build, each source given its defines
#    (space-separated in the table), all linked against the engine. The JS
#    harness also gets its sanitizer-only mode: its oracles stop on invalid
#    input that the nightly fuzz lane classifies as known (see its header).
fuzz=("${flags[@]}")
for f in ${LIB_FUZZING_ENGINE}; do fuzz+=("--linkopt=${f}"); done
targets=()
for h in "${HARNESSES[@]}"; do
  IFS='|' read -r label _ src defines _ <<<"${h}"
  copts=""
  for d in ${defines}; do copts+="${copts:+,}-D${d}"; done
  fuzz+=("--per_file_copt=${src}@${copts}")
  targets+=("${label}")
done
bazel build "${fuzz[@]}" -- "${targets[@]}"

# 3. Binaries, the file-based seed corpora, the dictionaries and the options
#    files into $OUT.
for h in "${HARNESSES[@]}"; do
  IFS='|' read -r label name _ _ seeds <<<"${h}"
  cp -f "$(bin_of "${label}")" "${OUT}/${name}"
  case "${seeds}" in
    dir:*)
      rm -f "${OUT}/${name}_seed_corpus.zip"
      zip -j -q "${OUT}/${name}_seed_corpus.zip" "${seeds#dir:}"/* ;;
  esac
  if [ -f ".oss-fuzz/dicts/${name}.dict" ]; then
    cp -f ".oss-fuzz/dicts/${name}.dict" "${OUT}/${name}.dict"
  fi
  if [ -f ".oss-fuzz/options/${name}.options" ]; then
    cp -f ".oss-fuzz/options/${name}.options" "${OUT}/${name}.options"
  fi
done

# 4. For the coverage build, the sources as the compiler saw them: Bazel
#    compiles from its execution root with workspace-relative paths, and the
#    report resolves them against $OUT/proc/self/cwd. The include list covers
#    the inline-implementation files that headers and sources #include
#    (jsoncpp's json_valueiterator.inl is one): a file missing here fails the
#    report with "is not a file".
if [ "${SANITIZER:-}" = coverage ]; then
  mkdir -p "${OUT}/proc/self/cwd"
  rsync -aLkm \
    --include '*.h' --include '*.hh' --include '*.hpp' --include '*.inc' \
    --include '*.c' --include '*.cc' --include '*.cpp' \
    --include '*.cxx' --include '*.hxx' --include '*.inl' --include '*.ipp' \
    --include '*.tcc' --include '*.def' --include '*/' \
    --exclude '*' \
    "$(bazel info execution_root)/" "${OUT}/proc/self/cwd/"
fi

# The coverage build copies $SRC into $OUT afterwards, following symlinks:
# without this, Bazel's convenience symlinks would drag its whole output tree
# along.
rm -f bazel-bin bazel-out bazel-testlogs "bazel-$(basename "$(pwd)")"
bazel shutdown
