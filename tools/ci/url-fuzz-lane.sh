#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# url-fuzz-lane.sh - the body of the nightly URL fuzz lanes (pipeline-nightly
# jobs fuzz-url and fuzz-url-arm64), run inside the dev container from the
# repository root:
#
#   url-fuzz-lane.sh BIN_DIR WORK_DIR SECONDS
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

[ $# -eq 3 ] || { echo "Usage: $0 BIN_DIR WORK_DIR SECONDS" >&2; exit 2; }
BIN="$1"
WORK="$2"
SECONDS_PER_MODE="$3"
case "${SECONDS_PER_MODE}" in '' | *[!0-9]*) echo "SECONDS must be a number" >&2; exit 2 ;; esac

export ASAN_OPTIONS="handle_abort=1:allow_addr2line=true:detect_odr_violation=1:detect_leaks=0"
export UBSAN_OPTIONS="halt_on_error=true:print_stacktrace=1"
DICT=.oss-fuzz/dicts/google_url_fuzzer.dict

mkdir -p "${WORK}/seeds" "${WORK}/corpus" "${WORK}/crashes"
: > "${WORK}/replay.log"
: > "${WORK}/fuzz.log"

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
  local bin="$1"
  "${BIN}/${bin}" "${WORK}/corpus" \
    -max_total_time="${SECONDS_PER_MODE}" \
    -max_len=65536 \
    -timeout=30 \
    -rss_limit_mb=4096 \
    -dict="${DICT}" \
    -artifact_prefix="${WORK}/crashes/" \
    -print_final_stats=1 >> "${WORK}/fuzz.log" 2>&1
}
# libFuzzer's last status line, without the mutation (MS:) and dictionary
# (DE:) parts, which can quote input bytes.
status() { grep -aE '^#[0-9]+' "${WORK}/fuzz.log" | tail -1 | sed -E 's/ (MS|DE):.*//'; }
fuzz url_fuzz_lf
inv_rc=$?
echo "invariant mode: rc=${inv_rc}; $(status)"
fuzz url_diff_fuzz_lf
diff_rc=$?
echo "differential mode: rc=${diff_rc}; $(status)"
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
