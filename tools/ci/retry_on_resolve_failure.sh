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
# - Exit 0: done. A non-zero exit is retried only when the output names a
#   resolve failure ("Unknown host" or "Temporary failure in name resolution")
#   AND names no other failure class (checksum or integrity mismatch, an HTTP
#   4xx, not found, unauthorized, forbidden). Anything else fails at once with
#   the command's own exit status.
# - At most 3 attempts. Between them it sleeps RESOLVE_RETRY_SLEEPS seconds
#   (default "10 30", one value per retry; tests set "0 0"). Each retry prints
#   a ::warning:: line; giving up prints an ::error:: line and returns the
#   last attempt's exit status.
set -uo pipefail

if [ "$#" -lt 1 ]; then
  echo "usage: $0 <command> [<arg>...]" >&2
  exit 2
fi

RESOLVE_RE='Unknown host|Temporary failure in name resolution'
# Failure classes a retry must never paper over, even when a resolve error
# appears next to them in the same output.
OTHER_RE='[Cc]hecksum|[Hh]ash mismatch|sha256 mismatch|[Ii]ntegrity|returned 4[0-9][0-9]|(^|[^0-9])40[0-9] [A-Z]|Not Found|[Uu]nauthorized|[Ff]orbidden'

read -r -a sleeps <<< "${RESOLVE_RETRY_SLEEPS:-10 30}"
max=3
log="$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/resolve-retry.XXXXXX")" || exit 1
trap 'rm -f "$log"' EXIT

attempt=1
while :; do
  "$@" 2>&1 | tee "$log"
  rc="${PIPESTATUS[0]}"
  [ "$rc" -eq 0 ] && exit 0
  if ! grep -qE "$RESOLVE_RE" "$log"; then
    exit "$rc"
  fi
  if grep -qE "$OTHER_RE" "$log"; then
    echo "::error::$1 failed with a name-resolution error AND another download error (not retried)" >&2
    exit "$rc"
  fi
  if [ "$attempt" -ge "$max" ]; then
    echo "::error::$1 failed on name resolution in all $max attempts" >&2
    exit "$rc"
  fi
  s="${sleeps[$((attempt - 1))]:-30}"
  echo "::warning::$1 failed on a name-resolution error (attempt $attempt of $max), retrying in ${s}s" >&2
  sleep "$s"
  attempt=$((attempt + 1))
done
