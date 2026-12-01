#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# url-fuzz-lane.sh - the body of the nightly URL fuzz lanes (pipeline-nightly
# jobs fuzz-url and fuzz-url-arm64), run inside the dev container from the
# repository root:
#
#   url-fuzz-lane.sh BIN_DIR WORK_DIR SECONDS
#   url-fuzz-lane.sh --self-test
#
# BIN_DIR holds the four builds of pagespeed/kernel/http/google_url_fuzz.cc:
# url_fuzz_replay and url_diff_fuzz_replay (ASan, deterministic replay;
# invariant and differential mode) and url_fuzz_lf and url_diff_fuzz_lf
# (ASan plus libFuzzer). WORK_DIR/corpus is the persisted corpus (restored
# by the caller, may be empty). The lane:
#   1. seeds WORK_DIR/corpus from the URL corpus and the harness's own seeds
#      (WORK_DIR/seeds);
#   2. replays the seeds in both modes (the regression floor);
#   3. runs libFuzzer for SECONDS in the invariant mode, then for SECONDS in
#      the differential mode, units into WORK_DIR/crashes; inputs up to
#      64 KiB with a 30 s limit per input, so an input that takes quadratic
#      time is a finding;
#   4. scrubs the corpus (tools/ci/scrub-fuzz-corpus.sh, with the
#      differential replay): an input that fails on this commit moves to
#      WORK_DIR/crashes, so the corpus the caller caches holds no reproducer.
#
# A failing input is a reproducer, and this repository is public: the
# harness's reports, the sanitizer output and the units go only to
# WORK_DIR/crashes and WORK_DIR/*.log, which the caller uploads only
# encrypted. Stdout gets libFuzzer's status lines and counts. The verdict is
# written to WORK_DIR/result as key=value lines: replay_rc, inv_rc, diff_rc,
# units, scrub_rc (0: the corpus may be cached), removed. The exit code is 0
# unless the arguments are wrong; the caller gates on the result.

set -uo pipefail

# The counters of the last libFuzzer status line of LOG, nothing else. A
# crash report quotes the unit, and a unit can look like a status line, so
# the log is cut at the first report: a sanitizer or libFuzzer
# `==<pid>== ERROR` line, a `runtime error:` or `SUMMARY:` line, or a
# fork-mode parent's `INFO: log from the inner process:` (a sanitizer
# warning does not cut it). Only the counters of a line in libFuzzer's exact
# status shape are printed (`#<n>: cov: <n> ft: <n> corp: <n>` in fork mode,
# `#<n> <EVENT> cov: <n> ft: <n> corp: <n>` otherwise), never the rest of
# the line: a harness can print an input on the same line. The same filter
# as tools/ci/fuzz-evidence.sh in mod_pagespeed's fuzz lanes.
status_line() {
  sed -e '/^INFO: log from the inner process:/,$d' -e '/^==[0-9]*==[[:space:]]*ERROR/,$d' \
    -e '/runtime error:/,$d' -e '/^SUMMARY:/,$d' "$1" |
    grep -aoE '^#[0-9]+(:|[[:space:]]+(INITED|NEW|REDUCE|RELOAD|pulse|DONE))[[:space:]]+cov: [0-9]+ ft: [0-9]+ corp: [0-9]+' |
    tail -1 | tr '\t' ' '
}

if [ "${1:-}" = --self-test ]; then
  t="$(mktemp -d)"
  trap 'rm -rf "$t"' EXIT
  fails=0
  check() { if [ "$2" = "$3" ]; then echo "ok: $1"; else echo "FAIL: $1: expected [$2], got [$3]" >&2; fails=$((fails + 1)); fi; }
  # Fork mode: the parent's status lines, then an inner log whose unit is
  # written to look like a status line.
  printf '%s\n' \
    '#100: cov: 10 ft: 20 corp: 30 exec/s: 0 oom/timeout/crash: 0/0/0 time: 1s job: 1 dft_time: 0' \
    'INFO: log from the inner process:' \
    '#7: cov: 1 ft: 1 corp: 1 SECRET-UNIT' \
    '#200: cov: 99 ft: 99 corp: 99 SECRET-AFTER' > "$t/fork.log"
  check "fork mode: the parent's status line" "#100: cov: 10 ft: 20 corp: 30" "$(status_line "$t/fork.log")"
  # Plain mode: status lines with their mutation parts, then a crash report
  # whose unit is written to look like a status line.
  printf '%s\n' \
    $'#5\tNEW    cov: 3 ft: 4 corp: 2/9b lim: 4 exec/s: 0 rss: 30Mb L: 3/3 MS: 1 InsertByte- DE: "SECRET-DICT"-' \
    '==12== ERROR: libFuzzer: deadly signal' \
    'MS: 1 CopyPart-; base unit: 0' \
    '#9	DONE   cov: 1 ft: 1 corp: 1 SECRET-UNIT' > "$t/plain.log"
  got="$(status_line "$t/plain.log")"
  check "plain mode: the last status line before the report" "1" "$(printf '%s' "$got" | grep -c '^#5')"
  check "no unit, mutation or dictionary text" "0" "$(printf '%s' "$got" | grep -cE 'SECRET|MS:|DE:')"
  printf '%s\n' $'#1\tINITED cov: 1 ft: 1 corp: 1/1b' '==51==WARNING: Failed to use and restart external symbolizer!' \
    $'#8\tNEW    cov: 2 ft: 2 corp: 2/2b' > "$t/warn.log"
  check "a sanitizer warning does not cut the log" "1" "$(status_line "$t/warn.log" | grep -c '^#8')"
  # A harness that prints the input on a status line, and a fork-mode
  # parent that re-prints an inner line.
  printf '%s\n' $'#6\tNEW    cov: 1 ft: 1 corp: 1 <script>SECRET-UNIT-BYTES</script>' > "$t/inline.log"
  check "an input on a status line is cut to the counters" "#6 NEW    cov: 1 ft: 1 corp: 1" "$(status_line "$t/inline.log")"
  printf '%s\n' '#7: cov: 1 ft: 1 corp: 1 SECRET-UNIT ERROR:' > "$t/reprint.log"
  check "a re-printed inner line is cut to the counters" "#7: cov: 1 ft: 1 corp: 1" "$(status_line "$t/reprint.log")"
  printf '%s\n' '#3 a unit only: cov: 1 ft: 1 corp: 1' 'hello' > "$t/other.log"
  check "a line of another shape is not a status line" "" "$(status_line "$t/other.log")"
  [ "$fails" -eq 0 ] && { echo "url-fuzz-lane self-test: all checks passed"; exit 0; }
  echo "url-fuzz-lane self-test: ${fails} check(s) FAILED" >&2
  exit 1
fi

[ $# -eq 3 ] || { echo "Usage: $0 BIN_DIR WORK_DIR SECONDS | --self-test" >&2; exit 2; }
# The status filter guards the public log; refuse to run without it.
bash "${BASH_SOURCE[0]}" --self-test >/dev/null 2>&1 ||
  { echo "url-fuzz-lane: the status filter self-test failed" >&2; exit 1; }
BIN="$1"
WORK="$2"
SECONDS_PER_MODE="$3"
case "${SECONDS_PER_MODE}" in '' | *[!0-9]*) echo "SECONDS must be a number" >&2; exit 2 ;; esac

export ASAN_OPTIONS="handle_abort=1:allow_addr2line=true:detect_odr_violation=1:detect_leaks=0"
export UBSAN_OPTIONS="halt_on_error=true:print_stacktrace=1"
DICT=.oss-fuzz/dicts/google_url_fuzzer.dict

mkdir -p "${WORK}/seeds" "${WORK}/corpus" "${WORK}/crashes"
: > "${WORK}/replay.log"
: > "${WORK}/fuzz-invariant.log"
: > "${WORK}/fuzz-differential.log"

# 1. Seeds. -n: never overwrite what the persisted corpus grew.
python3 tools/url-corpus/fuzz_seeds.py \
  test/pagespeed/kernel/http/testdata/url-corpus-v1.tsv "${WORK}/seeds" \
  >> "${WORK}/replay.log" 2>&1
"${BIN}/url_fuzz_replay" --dump_corpus="${WORK}/seeds" >> "${WORK}/replay.log" 2>&1
cp -n "${WORK}/seeds"/* "${WORK}/corpus"/ 2>/dev/null

# 2. The regression floor, both modes.
replay_rc=0
for mode in url_fuzz_replay url_diff_fuzz_replay; do
  find "${WORK}/seeds" -type f -print0 |
    xargs -0 "${BIN}/${mode}" >> "${WORK}/replay.log" 2>&1 || replay_rc=1
done
echo "seed replay (both modes): $([ "${replay_rc}" = 0 ] && echo clean || echo FAILED)"

# 3. libFuzzer, invariant mode then differential mode.
fuzz() {
  local bin="$1" log="$2"
  "${BIN}/${bin}" "${WORK}/corpus" \
    -max_total_time="${SECONDS_PER_MODE}" \
    -max_len=65536 \
    -timeout=30 \
    -rss_limit_mb=4096 \
    -dict="${DICT}" \
    -artifact_prefix="${WORK}/crashes/" \
    -print_final_stats=1 >> "${log}" 2>&1
}
fuzz url_fuzz_lf "${WORK}/fuzz-invariant.log"
inv_rc=$?
echo "invariant mode: rc=${inv_rc}; $(status_line "${WORK}/fuzz-invariant.log")"
fuzz url_diff_fuzz_lf "${WORK}/fuzz-differential.log"
diff_rc=$?
echo "differential mode: rc=${diff_rc}; $(status_line "${WORK}/fuzz-differential.log")"
units="$(find "${WORK}/crashes" -type f | wc -l | tr -d ' ')"

# 4. Scrub the corpus before anything caches it.
bash tools/ci/scrub-fuzz-corpus.sh "${WORK}/corpus" "${WORK}/crashes" \
  "${BIN}/url_diff_fuzz_replay" "${WORK}/scrub.log"
scrub_rc=$?
removed="$(grep -c '^corpus-fail ' "${WORK}/scrub.log" 2>/dev/null || true)"

{
  echo "replay_rc=${replay_rc}"
  echo "inv_rc=${inv_rc}"
  echo "diff_rc=${diff_rc}"
  echo "units=${units}"
  echo "scrub_rc=${scrub_rc}"
  echo "removed=${removed:-0}"
} > "${WORK}/result"
echo "units: ${units}; corpus inputs failing on this commit: ${removed:-0}"
exit 0
