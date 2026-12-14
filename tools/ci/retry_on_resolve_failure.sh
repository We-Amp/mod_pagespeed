#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Run a dependency download command (bazel fetch / bazel vendor) and run it
# again when, and only when, it failed on a name-resolution error. A runner's
# resolver can miss a lookup under load, and Bazel reports that as
# "Unknown host: <host>" (UnrecoverableHttpException), which its own
# --experimental_repository_downloader_retries does not retry.
#
# Usage: retry_on_resolve_failure.sh <command> [<arg>...]
#
# - The command's output (stdout and stderr, merged) streams through tee to
#   the job log and to a temp file that is read once the command exits.
# - Exit 0: done. A non-zero exit is retried only when all of these hold for
#   the output, WARNING: lines left out (Bazel logs a download it then
#   recovers from through a mirror as a warning):
#     1. some line names a resolve failure ("Unknown host" or "Temporary
#        failure in name resolution");
#     2. every download or git error line ("Error downloading", "Error in
#        download", "failed to fetch", "download failed", "error running '",
#        and git's "fatal:", "error:" and "remote:" lines) names one of those
#        two resolve phrases, so a download or clone that failed any other
#        way (git's own "Could not resolve host" included) fails closed,
#        whatever its wording;
#     3. no line names another failure class: a checksum or integrity
#        mismatch, an HTTP status (4xx/5xx), "not found", a timeout, a TLS or certificate
#        failure, an authentication or permission failure, a missing target,
#        an out-of-date lock file.
#   Anything else fails at once with the command's own exit status.
# - At most 3 attempts. Between them it sleeps RESOLVE_RETRY_SLEEPS seconds
#   (default "10 30", one value per retry; tests set "0 0"). Each retry prints
#   a ::warning:: line; giving up prints an ::error:: line and returns the
#   last attempt's exit status. INT or TERM ends it with status 130 or 143:
#   during the backoff at once, while the command runs once the command
#   exits.
set -uo pipefail

if [ "$#" -lt 1 ]; then
  echo "usage: $0 <command> [<arg>...]" >&2
  exit 2
fi

RESOLVE_RE='Unknown host|Temporary failure in name resolution'
# A warning line, optionally behind color codes.
WARNING_RE="^[[:space:]]*($(printf '\033')\\[[0-9;]*m)*WARNING:"
DOWNLOAD_ERROR_RE="Error downloading|Error in download|[Ff]ailed to fetch|[Dd]ownload failed|^fatal:|^remote:|^error:|error running '"
# Failure classes a retry must never paper over, even next to a resolve error.
OTHER_RE='[Cc]hecksum (was|mismatch|did not match|verification failed)|[Hh]ash mismatch|[Ss]ha256 mismatch|[Ii]ntegrity (check )?(failed|mismatch)|does not match the expected|returned( error:)? [1-5][0-9][0-9]|[Ss]tatus( code)?:? [1-5][0-9][0-9]|Bad Gateway|Service Unavailable|Gateway Time-?out|Internal Server Error|Too Many Requests|[Nn]ot [Ff]ound|[Uu]nauthorized|[Ff]orbidden|[Tt]imed out|SocketTimeout|[Cc]onnect(ion)? timeout|[Rr]ead timeout|[Tt]imeout (expired|exceeded)|PKIX|SSLHandshake|SSLException|SSL_ERROR|TLS handshake|handshake_failure|[Cc]ertificate|[Aa]uthentication failed|[Pp]ermission denied|could not read Username|no such target|lock(file)? is no longer up-to-date'

read -r -a sleeps <<< "${RESOLVE_RETRY_SLEEPS:-10 30}"
max=3
log="$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/resolve-retry.XXXXXX")" || exit 1
body="${log}.body"
sleeper=""
trap 'rm -f "$log" "$body"' EXIT
trap '[ -z "$sleeper" ] || kill "$sleeper" 2>/dev/null; exit 130' INT
trap '[ -z "$sleeper" ] || kill "$sleeper" 2>/dev/null; exit 143' TERM

# 0 when the output in $log is a name-resolution failure and nothing else.
resolve_only() {
  grep -vE "$WARNING_RE" "$log" > "$body"
  grep -qE "$RESOLVE_RE" "$body" || return 1
  if awk -v d="$DOWNLOAD_ERROR_RE" -v r="$RESOLVE_RE" \
      '$0 ~ d && $0 !~ r { f = 1 } END { exit !f }' "$body"; then
    return 2
  fi
  if grep -qE "$OTHER_RE" "$body"; then
    return 2
  fi
  return 0
}

attempt=1
while :; do
  "$@" 2>&1 | tee "$log"
  rc="${PIPESTATUS[0]}"
  [ "$rc" -eq 0 ] && exit 0
  resolve_only
  case $? in
    0) ;;
    1) exit "$rc" ;;
    *)
      echo "::error::$1 failed with a name-resolution error AND another error (not retried)" >&2
      exit "$rc" ;;
  esac
  if [ "$attempt" -ge "$max" ]; then
    echo "::error::$1 failed on name resolution in all $max attempts" >&2
    exit "$rc"
  fi
  s="${sleeps[$((attempt - 1))]:-30}"
  echo "::warning::$1 failed on a name-resolution error (attempt $attempt of $max), retrying in ${s}s" >&2
  sleep "$s" &
  sleeper=$!
  wait "$sleeper"
  sleeper=""
  attempt=$((attempt + 1))
done
