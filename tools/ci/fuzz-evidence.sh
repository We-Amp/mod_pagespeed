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
#       COMMAND's exit code and the last libFuzzer status line (`#<n> ...`,
#       counters only: its MS: and DE: parts are cut off), and exits with COMMAND's exit code. libFuzzer's crash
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
  # The mutation (MS:) and dictionary (DE:) parts of a status line can quote
  # input bytes; they are cut off.
  status="$(grep -aE '^#[0-9]+[[:space:]]' "$log" | tail -1 | sed -E 's/[[:space:]](MS|DE):.*//' |
    tr -cd '[:print:]' | cut -c1-200)"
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
