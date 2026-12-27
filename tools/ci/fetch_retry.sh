#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Download one file with retries, so a short outage of a download host does
# not fail a CI job. A 5xx, 403 (GitHub's answer over its rate limit), 408 or
# 429 answer and a failed or cut-off connection are tried again after 1, 2,
# 4, ... seconds. Any other 4xx (a 404: the file is
# not there) and a checksum mismatch are NOT retried: they are hard failures.
#
# Usage: fetch_retry.sh <url> <dest> [<sha256>]
#   <sha256>  when given, the download is verified before it is moved to
#             <dest>; on a mismatch nothing is left at <dest> and the exit
#             status is 3.
# Env:   FETCH_RETRY_COUNT         retries after the first attempt (default 8)
#        FETCH_RETRY_MAX_TIME      window in seconds in which a new attempt may
#                                  start (default 90)
#        FETCH_ATTEMPT_MAX_TIME    hard cap on one attempt in seconds, connect
#                                  included (default 60)
#        FETCH_STALL_TIME          abort an attempt that moves under 1 KiB/s
#                                  for this many seconds (default 60)
#        FETCH_CONNECT_TIMEOUT     connect timeout in seconds (default 20)
#        FETCH_HEADER_FILE         file with request headers to add, one per
#                                  line (a token must not be an argument)
# Bound: one call takes at most FETCH_RETRY_MAX_TIME + FETCH_ATTEMPT_MAX_TIME
#        seconds (150 by default): the last attempt starts inside the window
#        and is cut off by its own cap, so a stalled or trickling transfer can
#        never run on to the job timeout.
# Exit:  0 ok, 2 usage, 3 checksum mismatch, otherwise curl's status.
set -euo pipefail

if [ "$#" -lt 2 ] || [ "$#" -gt 3 ]; then
  echo "usage: $0 <url> <dest> [<sha256>]" >&2
  exit 2
fi
url="$1" dest="$2" want="${3:-}"

sha256_of() {
  if command -v sha256sum >/dev/null 2>&1; then sha256sum "$1" | awk '{print $1}'
  else shasum -a 256 "$1" | awk '{print $1}'; fi
}

mkdir -p "$(dirname "$dest")"
tmp="$(mktemp "${dest}.XXXXXX")"
trap 'rm -f "$tmp"' EXIT

args=(-fsSL
  --max-time "${FETCH_ATTEMPT_MAX_TIME:-60}"
  --speed-limit 1024 --speed-time "${FETCH_STALL_TIME:-60}"
  --connect-timeout "${FETCH_CONNECT_TIMEOUT:-20}")
[ -z "${FETCH_HEADER_FILE:-}" ] || args+=(-H "@${FETCH_HEADER_FILE}")

# Not curl's own --retry: without --retry-all-errors it gives up on a reset
# connection, and with it it also repeats a 404.
started=$SECONDS pause=1 retries=0
while :; do
  rc=0
  status="$(curl "${args[@]}" -w '%{http_code}' -o "$tmp" "$url")" || rc=$?
  [ "$rc" -ne 0 ] || break
  case "$status" in
    403|408|429) ;;
    4??) echo "fetch_retry: $url answered $status (not retried)" >&2; exit "$rc" ;;
  esac
  if [ "$retries" -ge "${FETCH_RETRY_COUNT:-8}" ] ||
     [ $((SECONDS - started + pause)) -gt "${FETCH_RETRY_MAX_TIME:-90}" ]; then
    echo "fetch_retry: $url failed $((retries + 1)) times (curl $rc, status $status)" >&2
    exit "$rc"
  fi
  retries=$((retries + 1))
  echo "fetch_retry: $url failed (curl $rc, status $status), retry $retries in ${pause}s" >&2
  sleep "$pause"
  pause=$((pause * 2))
done

if [ -n "$want" ]; then
  got="$(sha256_of "$tmp")"
  if [ "$got" != "$want" ]; then
    echo "fetch_retry: sha256 mismatch for $url (expected $want, got $got)" >&2
    exit 3
  fi
fi
mv -f "$tmp" "$dest"
trap - EXIT
