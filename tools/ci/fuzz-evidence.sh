#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# fuzz-evidence.sh - keep fuzz reproducers off the public record. A failing
# fuzz input is a reproducer, and this repository's CI logs, job summaries,
# artifacts and caches are public, so the fuzz lanes route everything that
# can carry an input through this script:
#
#   fuzz-evidence.sh quiet LOG -- COMMAND [ARG...]
#       Runs COMMAND with all of its output appended to LOG. Prints only
#       COMMAND's exit code and the counters of the last libFuzzer status
#       line (`#<n> ... cov: <n> ft: <n> corp: <n>`, nothing else), and exits with COMMAND's exit code. libFuzzer's crash
#       report, which quotes the input, stays in LOG.
#
#   fuzz-evidence.sh encrypt OUT BASE PATH...
#       Packs the PATHs (relative to BASE; missing ones are skipped) into one
#       tar and encrypts it with age to the recipient in
#       tools/ci/fuzz-evidence-recipient.txt (FUZZ_EVIDENCE_RECIPIENT_FILE
#       overrides it) as OUT. Fails closed: when there is nothing to pack or
#       the encryption fails, OUT does not exist afterwards and the exit code
#       is 1. Nothing is written unencrypted outside BASE.
#
#   fuzz-evidence.sh --self-test

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

quiet() {
  local log="$1"
  shift
  [ "${1:-}" = -- ] && shift
  [ $# -gt 0 ] || { echo "quiet: no command" >&2; return 2; }
  mkdir -p "$(dirname "$log")"
  "$@" >> "$log" 2>&1
  local rc=$?
  local status
  # A crash report quotes the unit, and a unit can look like a status line:
  # the log is cut at the first report (a sanitizer or libFuzzer
  # `==<pid>== ERROR` line, a `runtime error:` or `SUMMARY:` line, or a
  # fork-mode parent's `INFO: log from the inner process:`), and only the
  # counters of a line in libFuzzer's exact status shape are printed
  # (`#<n>: cov: <n> ft: <n> corp: <n>` in fork mode,
  # `#<n> <EVENT> cov: <n> ft: <n> corp: <n>` otherwise), never the rest of
  # the line: a harness can print an input on the same line.
  status="$(sed -e '/^INFO: log from the inner process:/,$d' -e '/^==[0-9]*==[[:space:]]*ERROR/,$d' \
    -e '/runtime error:/,$d' -e '/^SUMMARY:/,$d' "$log" |
    grep -aoE '^#[0-9]+(:|[[:space:]]+(INITED|NEW|REDUCE|RELOAD|pulse|DONE))[[:space:]]+cov: [0-9]+ ft: [0-9]+ corp: [0-9]+' |
    tail -1 | tr '\t' ' ')"
  echo "rc=${rc}${status:+; last status: ${status}}"
  return "$rc"
}

encrypt() {
  local out="$1" base="$2"
  local recipients="${FUZZ_EVIDENCE_RECIPIENT_FILE:-${HERE}/fuzz-evidence-recipient.txt}"
  shift 2
  rm -f "$out"
  local -a present=()
  local p
  for p in "$@"; do
    [ -e "${base}/${p}" ] && present+=("$p")
  done
  if [ ${#present[@]} -eq 0 ]; then
    echo "encrypt: no evidence to pack" >&2
    return 1
  fi
  if ! command -v age >/dev/null 2>&1; then
    echo "encrypt: age is not installed; nothing is written" >&2
    return 1
  fi
  if [ ! -s "$recipients" ]; then
    echo "encrypt: no recipient file; nothing is written" >&2
    return 1
  fi
  mkdir -p "$(dirname "$out")"
  if ! tar -C "$base" -cf - "${present[@]}" 2>/dev/null |
      age -R "$recipients" -o "$out"; then
    rm -f "$out"
    echo "encrypt: encryption failed; nothing is written" >&2
    return 1
  fi
  [ -s "$out" ] || { rm -f "$out"; echo "encrypt: empty output" >&2; return 1; }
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
  # A mock fuzzer: status lines, then a report quoting the input.
  cat > "$tmp/fuzzer" <<'MOCK'
#!/usr/bin/env bash
echo "#1 INITED cov: 10 ft: 10 corp: 1/1b exec/s: 0 rss: 30Mb"
echo "#200 DONE cov: 12 ft: 14 corp: 2/9b exec/s: 100 rss: 31Mb"
echo "#201 NEW cov: 13 ft: 15 corp: 3/9b lim: 4 MS: 1 InsertByte- DE: \"SECRET\"-"
echo "==1==ERROR: AddressSanitizer: heap-buffer-overflow" >&2
echo "SECRET-INPUT-BYTES" >&2
exit 77
MOCK
  chmod +x "$tmp/fuzzer"
  local out rc
  out="$(quiet "$tmp/logs/fuzz.log" -- "$tmp/fuzzer")"
  rc=$?
  check "quiet passes the exit code through" "77" "$rc"
  check "quiet prints no input" "0" "$(printf '%s' "$out" | grep -c SECRET)"
  check "quiet prints the last status line" "1" "$(printf '%s' "$out" | grep -c '#201 NEW')"
  check "quiet cuts the mutation and dictionary parts" "0" "$(printf '%s' "$out" | grep -cE 'MS:|DE:')"
  check "the log keeps the report" "1" "$(grep -c SECRET-INPUT-BYTES "$tmp/logs/fuzz.log")"

  # A unit written to look like a status line, after a fork-mode parent's
  # inner-process log and after a crash report.
  cat > "$tmp/forker" <<'MOCK'
#!/usr/bin/env bash
echo "#100: cov: 10 ft: 20 corp: 30 exec/s: 0 oom/timeout/crash: 0/0/1 time: 1s"
echo "INFO: log from the inner process:"
echo "#7: cov: 1 ft: 1 corp: 1 SECRET-UNIT"
echo "#200: cov: 99 ft: 99 corp: 99 SECRET-AFTER"
exit 1
MOCK
  cat > "$tmp/crasher" <<'MOCK'
#!/usr/bin/env bash
printf '#5\tNEW    cov: 3 ft: 4 corp: 2/9b lim: 4 exec/s: 0 rss: 30Mb\n'
echo "==12== ERROR: libFuzzer: deadly signal"
printf '#9\tDONE   cov: 1 ft: 1 corp: 1 SECRET-UNIT\n'
exit 1
MOCK
  cat > "$tmp/warner" <<'MOCK'
#!/usr/bin/env bash
printf '#1\tINITED cov: 1 ft: 1 corp: 1/1b\n'
echo "==51==WARNING: Failed to use and restart external symbolizer!"
printf '#8\tNEW    cov: 2 ft: 2 corp: 2/2b\n'
MOCK
  # A harness that prints the input on a status line, and a fork-mode
  # parent that re-prints an inner line.
  cat > "$tmp/inline" <<'MOCK'
#!/usr/bin/env bash
printf '#6\tNEW    cov: 1 ft: 1 corp: 1 <script>SECRET-UNIT-BYTES</script>\n'
exit 1
MOCK
  cat > "$tmp/reprint" <<'MOCK'
#!/usr/bin/env bash
echo "#7: cov: 1 ft: 1 corp: 1 SECRET-UNIT ERROR:"
exit 1
MOCK
  chmod +x "$tmp/forker" "$tmp/crasher" "$tmp/warner" "$tmp/inline" "$tmp/reprint"
  out="$(quiet "$tmp/logs/fork.log" -- "$tmp/forker")"
  check "fork mode: no unit from the inner log" "0" "$(printf '%s' "$out" | grep -c SECRET)"
  check "fork mode: the parent's status line" "1" "$(printf '%s' "$out" | grep -c '#100: cov: 10')"
  out="$(quiet "$tmp/logs/crash.log" -- "$tmp/crasher")"
  check "after a crash report: no unit" "0" "$(printf '%s' "$out" | grep -c SECRET)"
  check "after a crash report: the last status line before it" "1" "$(printf '%s' "$out" | grep -c '#5 NEW')"
  out="$(quiet "$tmp/logs/inline.log" -- "$tmp/inline")"
  check "an input on a status line is not printed" "0" "$(printf '%s' "$out" | grep -c SECRET)"
  check "its counters are" "1" "$(printf '%s' "$out" | grep -c '#6 NEW    cov: 1 ft: 1 corp: 1$')"
  out="$(quiet "$tmp/logs/reprint.log" -- "$tmp/reprint")"
  check "a re-printed inner line is cut to its counters" "0" "$(printf '%s' "$out" | grep -cE 'SECRET|ERROR')"
  out="$(quiet "$tmp/logs/warn.log" -- "$tmp/warner")"
  check "a sanitizer warning does not cut the log" "1" "$(printf '%s' "$out" | grep -c '#8 NEW')"

  mkdir -p "$tmp/ev/crashes"
  echo "SECRET-INPUT-BYTES" > "$tmp/ev/crashes/crash-1"
  FUZZ_EVIDENCE_RECIPIENT_FILE="$tmp/missing" encrypt "$tmp/out.age" "$tmp/ev" crashes 2>/dev/null
  check "no recipient: fails" "1" "$?"
  check "no recipient: nothing written" "no" "$([ -e "$tmp/out.age" ] && echo yes || echo no)"
  encrypt "$tmp/out.age" "$tmp/ev" nothing-here 2>/dev/null
  check "nothing to pack: fails" "1" "$?"
  if command -v age >/dev/null 2>&1; then
    encrypt "$tmp/out.age" "$tmp/ev" crashes nothing-here
    check "encrypts what is present" "0" "$?"
    check "the output holds no plaintext" "0" "$(grep -ac SECRET "$tmp/out.age")"
    check "the output is age" "1" "$(head -c 40 "$tmp/out.age" | grep -ac 'age-encryption.org')"
  else
    echo "skip: age is not installed; the encryption cases did not run"
  fi
  if [ "$fails" -eq 0 ]; then
    echo "fuzz-evidence self-test: all checks passed"
    return 0
  fi
  echo "fuzz-evidence self-test: ${fails} check(s) FAILED" >&2
  return 1
}

case "${1:-}" in
  quiet) shift; quiet "$@" ;;
  encrypt) shift; [ $# -ge 3 ] || { echo "Usage: $0 encrypt OUT BASE PATH..." >&2; exit 2; }; encrypt "$@" ;;
  --self-test) self_test ;;
  *) echo "Usage: $0 quiet LOG -- COMMAND... | encrypt OUT BASE PATH... | --self-test" >&2; exit 2 ;;
esac
