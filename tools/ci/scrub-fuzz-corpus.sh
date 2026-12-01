#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# scrub-fuzz-corpus.sh - take every reproducer out of a fuzz corpus before it
# is cached or uploaded. The fuzz lanes publish their grown corpus (a cache
# that pull-request workflows, from forks too, can restore, and for the CSS
# lane an artifact), and a corpus input that passed on an earlier commit can
# fail on this one. So:
#   1. a corpus file named like a unit in CRASH_DIR (libFuzzer names both by
#      the input's SHA-1: crash-<sha1>, oom-, timeout-, leak-, slow-unit-) is
#      removed (the unit already holds the same bytes);
#   2. every remaining corpus file is replayed once through REPLAY_BIN (the
#      harness's deterministic build: its embedded seeds, then the files, in
#      batches). A replay fails when it exits non-zero OR its output holds a
#      sanitizer report (`runtime error:`, `ERROR: AddressSanitizer`,
#      `ERROR: LeakSanitizer`), whatever the exit code. Each file a replay
#      fails on is moved to CRASH_DIR as corpus-fail-<name>, so its bytes
#      leave the runner only inside the lane's encrypted evidence, and is
#      listed in LOG as `corpus-fail <name>`.
# All replay output goes to LOG, which the lanes upload only encrypted;
# stdout gets counts only. The sanitizer options default to the lanes' own
# (halt on the first report, with a stack trace) when the caller sets none.
#
#   scrub-fuzz-corpus.sh CORPUS_DIR CRASH_DIR REPLAY_BIN LOG
#   scrub-fuzz-corpus.sh --self-test
#
# Exit 0 when the corpus is safe to publish. Exit 1 when it is not: the
# replay fails on the embedded seeds alone (every file would look like a
# reproducer, so none can be told apart), or the replay binary cannot run.
# The caller then neither caches nor uploads the corpus.

set -uo pipefail

PER_FILE_TIMEOUT="${PER_FILE_TIMEOUT:-60}"
BATCH="${BATCH:-256}"
export ASAN_OPTIONS="${ASAN_OPTIONS:-handle_abort=1:allow_addr2line=true:detect_odr_violation=1}"
export UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=true:print_stacktrace=1}"

SANITIZER_REPORT='runtime error:|ERROR: AddressSanitizer|ERROR: LeakSanitizer'

# replay_ok LOG TIMEOUT REPLAY [FILE...]: the replay passes (exit 0 and no
# sanitizer report in its output); the output is appended to LOG.
replay_ok() {
  local log="$1" limit="$2" out rc
  shift 2
  out="$(mktemp)"
  timeout "$limit" "$@" > "$out" 2>&1
  rc=$?
  cat "$out" >> "$log"
  if [ "$rc" -ne 0 ] || grep -qE "$SANITIZER_REPORT" "$out"; then
    rm -f "$out"
    return 1
  fi
  rm -f "$out"
  return 0
}

scrub() {
  local corpus="$1" crashes="$2" replay="$3" log="$4"
  : > "$log"
  [ -d "$corpus" ] || { echo "scrub: no corpus directory"; return 0; }
  [ -x "$replay" ] || { echo "scrub: replay binary not executable" | tee -a "$log"; return 1; }
  mkdir -p "$crashes"

  local by_name=0 by_replay=0 kept=0 f name
  while IFS= read -r -d '' f; do
    name="$(basename "$f")"
    name="${name#crash-}"; name="${name#oom-}"; name="${name#timeout-}"
    name="${name#leak-}"; name="${name#slow-unit-}"
    if [ -e "${corpus}/${name}" ]; then
      rm -f "${corpus}/${name}"
      echo "removed ${name}: same input as $(basename "$f")" >> "$log"
      by_name=$((by_name + 1))
    fi
  done < <(find "$crashes" -type f \( -name 'crash-*' -o -name 'oom-*' -o -name 'timeout-*' \
    -o -name 'leak-*' -o -name 'slow-unit-*' \) -print0)

  if ! replay_ok "$log" "$PER_FILE_TIMEOUT" "$replay"; then
    echo "scrub: the replay fails on its embedded seeds alone; the corpus cannot be checked" | tee -a "$log"
    return 1
  fi
  # In batches (one process per batch); a batch that fails is replayed file
  # by file to find the files it fails on.
  local -a files=()
  while IFS= read -r -d '' f; do files+=("$f"); done < <(find "$corpus" -type f -print0)
  local i n=${#files[@]}
  for ((i = 0; i < n; i += BATCH)); do
    local -a batch=("${files[@]:i:BATCH}")
    if replay_ok "$log" "$((PER_FILE_TIMEOUT * ${#batch[@]}))" "$replay" "${batch[@]}"; then
      kept=$((kept + ${#batch[@]}))
      continue
    fi
    for f in "${batch[@]}"; do
      if replay_ok "$log" "$PER_FILE_TIMEOUT" "$replay" "$f"; then
        kept=$((kept + 1))
      else
        name="$(basename "$f")"
        mv -f "$f" "${crashes}/corpus-fail-${name}" || {
          rm -f "$f"
          echo "scrub: could not move ${name}" | tee -a "$log"
          return 1
        }
        echo "corpus-fail ${name}" >> "$log"
        by_replay=$((by_replay + 1))
      fi
    done
  done
  echo "scrub: kept ${kept}, removed ${by_name} named like a unit, moved ${by_replay} the replay fails on to the crash directory"
  return 0
}

self_test() {
  local tmp fails=0
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' RETURN
  check() {
    if [ "$2" = "$3" ]; then
      echo "ok: $1"
    else
      echo "FAIL: $1: expected [$2], got [$3]" >&2
      fails=$((fails + 1))
    fi
  }
  has() { if [ -e "$tmp/corpus/$1" ]; then echo yes; else echo no; fi; }
  crash() { if [ -e "$tmp/crashes/$1" ]; then echo yes; else echo no; fi; }
  # A mock replay: exits 1 on a file holding "BAD"; prints a UBSan report
  # but exits 0 on a file holding "UBSAN"; fails on every call while
  # $tmp/seeds-red exists.
  cat > "$tmp/replay" <<'MOCK'
#!/usr/bin/env bash
[ -e "$(dirname "$0")/seeds-red" ] && { echo "seed floor red"; exit 1; }
for f in "$@"; do
  if grep -q UBSAN "$f"; then echo "$f:1:2: runtime error: signed integer overflow"; fi
  if grep -q BAD "$f"; then echo "ERROR: oracle on $f"; exit 1; fi
done
exit 0
MOCK
  chmod +x "$tmp/replay"
  mkdir -p "$tmp/corpus" "$tmp/crashes"
  echo good > "$tmp/corpus/aaaa"
  echo good > "$tmp/corpus/bbbb"
  echo BAD > "$tmp/corpus/cccc"
  echo good > "$tmp/corpus/dddd"
  echo UBSAN > "$tmp/corpus/eeee"
  local k
  for k in 1 2 3 4 5; do echo good > "$tmp/corpus/ok$k"; done
  echo x > "$tmp/crashes/crash-bbbb"
  echo x > "$tmp/crashes/timeout-dddd"
  local out rc
  out="$(BATCH=3 scrub "$tmp/corpus" "$tmp/crashes" "$tmp/replay" "$tmp/log")"
  rc=$?
  check "a clean scrub exits 0" "0" "$rc"
  check "an input that passes stays" "yes" "$(has aaaa)"
  check "every passing input in a failing batch stays" "6" "$(find "$tmp/corpus" -type f | wc -l | tr -d ' ')"
  check "a corpus file named like a crash unit is removed" "no" "$(has bbbb)"
  check "a corpus file named like a timeout unit is removed" "no" "$(has dddd)"
  check "a corpus file the replay fails on leaves the corpus" "no" "$(has cccc)"
  check "and lands in the crash directory" "yes" "$(crash corpus-fail-cccc)"
  check "a UBSan report with exit 0 is a failure too" "no" "$(has eeee)"
  check "and that file lands in the crash directory" "yes" "$(crash corpus-fail-eeee)"
  check "the log lists both" "2" "$(grep -c '^corpus-fail ' "$tmp/log")"
  check "stdout has counts only" "0" "$(printf '%s' "$out" | grep -cE 'ERROR|runtime error')"
  check "the log has the replay output" "yes" "$(if grep -q 'runtime error' "$tmp/log"; then echo yes; else echo no; fi)"
  touch "$tmp/seeds-red"
  scrub "$tmp/corpus" "$tmp/crashes" "$tmp/replay" "$tmp/log" >/dev/null
  rc=$?
  check "a red seed replay marks the corpus unsafe" "1" "$rc"
  check "and moves nothing more" "yes" "$(has aaaa)"
  rm -f "$tmp/seeds-red"
  # A failing input that cannot be moved is still taken out of the corpus,
  # and the corpus is marked unsafe. (A read-only directory does not stop
  # root, so the case is skipped there.)
  if [ "$(id -u)" != 0 ]; then
    echo BAD > "$tmp/corpus/ffff"
    chmod a-w "$tmp/crashes"
    scrub "$tmp/corpus" "$tmp/crashes" "$tmp/replay" "$tmp/log" >/dev/null 2>&1
    rc=$?
    chmod u+w "$tmp/crashes"
    check "a failed move marks the corpus unsafe" "1" "$rc"
    check "and the input still leaves the corpus" "no" "$(has ffff)"
  fi
  if [ "$fails" -eq 0 ]; then
    echo "scrub-fuzz-corpus self-test: all checks passed"
    return 0
  fi
  echo "scrub-fuzz-corpus self-test: ${fails} check(s) FAILED" >&2
  return 1
}

if [ "${1:-}" = --self-test ]; then
  self_test
  exit $?
fi
[ $# -eq 4 ] || { echo "Usage: $0 CORPUS_DIR CRASH_DIR REPLAY_BIN LOG | --self-test" >&2; exit 2; }
scrub "$@"
