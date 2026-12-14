#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/retry_on_resolve_failure.sh with a fake command: no
# network, no bazel. A resolve failure followed by success is retried and
# passes with a ::warning::; three resolve failures give up after 3 attempts;
# a checksum mismatch, a 404, an auth failure, any other failure, a resolve
# error next to any other failure class, a download error worded any other
# way, and a resolve error seen only on a WARNING: line are not retried and
# keep the command's own exit status. A TERM during the backoff ends it at
# once.
#
# Run: tools/ci/test_retry_on_resolve_failure.sh

set -uo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT="${HERE}/retry_on_resolve_failure.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
FAILS=0

RESOLVE_MSG='ERROR: Error downloading [https://codeload.github.com/x/y/tar.gz/abc] to /o/external/y/temp/abc.tar.gz: Unknown host: codeload.github.com'
DNS_MSG='fatal: unable to access https://example.invalid/: Temporary failure in name resolution'
SUM_MSG='ERROR: Error downloading [https://example.invalid/a.tar.gz]: Checksum was 1111 but wanted 2222'
NOTFOUND_MSG='ERROR: Error downloading [https://example.invalid/a.tar.gz]: GET returned 404 Not Found'
AUTH_MSG='ERROR: Error downloading [https://example.invalid/a.tar.gz]: GET returned 401 Unauthorized'
OTHER_MSG='ERROR: no such package @@foo//: repository rule failed'

# Fake command: each call appends a line to FAKE_LOG, then takes the next
# "<exit>:<message>" from the FAKE_PLAN list (the last entry repeats). The
# message goes to stderr, to check that stderr is captured too.
cat > "${WORK}/fake" <<'FAKE'
#!/usr/bin/env bash
echo "call $*" >> "${FAKE_LOG}"
n=$(wc -l < "${FAKE_LOG}" | tr -d ' ')
entry=""
i=0
while IFS= read -r line; do
  i=$((i + 1)); entry="$line"
  [ "$i" -ge "$n" ] && break
done <<< "${FAKE_PLAN}"
code="${entry%%:*}" msg="${entry#*:}"
echo "fake: progress line ${n}"
[ -n "$msg" ] && printf '%b\n' "$msg" >&2
exit "$code"
FAKE
chmod +x "${WORK}/fake"

check() {
  local name="$1" want="$2" got="$3"
  if [ "$want" = "$got" ]; then echo "ok   $name"; else echo "FAIL $name: want '$want' got '$got'"; FAILS=$((FAILS + 1)); fi
}
has() { # name, needle, haystack
  case "$3" in *"$2"*) check "$1" yes yes ;; *) check "$1" yes no ;; esac
}
lacks() {
  case "$3" in *"$2"*) check "$1" no yes ;; *) check "$1" no no ;; esac
}

run_plan() { # plan -> sets rc, tries, out
  export FAKE_LOG="${WORK}/log" FAKE_PLAN="$1" RESOLVE_RETRY_SLEEPS="0 0" RUNNER_TEMP="${WORK}"
  : > "${FAKE_LOG}"
  out="$(bash "${SCRIPT}" "${WORK}/fake" fetch //:target 2>&1)"
  rc=$?
  tries=$(wc -l < "${FAKE_LOG}" | tr -d ' ')
}

# (a) A resolve failure, then success: retried, exit 0, warning printed.
run_plan "1:${RESOLVE_MSG}
0:"
check "(a) resolve then ok: exit 0" 0 "$rc"
check "(a) resolve then ok: 2 attempts" 2 "$tries"
has "(a) warning names the attempt" "::warning::${WORK}/fake failed on a name-resolution error (attempt 1 of 3)" "$out"
has "(a) output streams through (attempt 1)" "fake: progress line 1" "$out"
has "(a) output streams through (attempt 2)" "fake: progress line 2" "$out"
has "(a) stderr captured" "Unknown host: codeload.github.com" "$out"

# The other resolver wording is retried the same way.
run_plan "1:${DNS_MSG}
0:"
check "resolver wording: exit 0" 0 "$rc"; check "resolver wording: 2 attempts" 2 "$tries"

# (b) Checksum mismatch: not retried, original exit code.
run_plan "37:${SUM_MSG}"
check "(b) checksum: exit code kept" 37 "$rc"; check "(b) checksum: 1 attempt" 1 "$tries"
lacks "(b) checksum: no warning" "::warning::" "$out"

# (c) Three resolve failures: gives up after 3 attempts, failure exit.
run_plan "1:${RESOLVE_MSG}"
check "(c) resolve x3: exit 1" 1 "$rc"; check "(c) resolve x3: 3 attempts" 3 "$tries"
has "(c) warning for attempt 2" "(attempt 2 of 3)" "$out"
lacks "(c) no warning for attempt 3" "(attempt 3 of 3)" "$out"
has "(c) error on give-up" "::error::${WORK}/fake failed on name resolution in all 3 attempts" "$out"

# (d) 404: not retried.
run_plan "1:${NOTFOUND_MSG}"
check "(d) 404: exit 1" 1 "$rc"; check "(d) 404: 1 attempt" 1 "$tries"

# Auth failure and an unrelated failure: not retried, exit code kept.
run_plan "2:${AUTH_MSG}"
check "auth: exit 2" 2 "$rc"; check "auth: 1 attempt" 1 "$tries"
run_plan "5:${OTHER_MSG}"
check "other: exit 5" 5 "$rc"; check "other: 1 attempt" 1 "$tries"

# (e) Resolve error and checksum mismatch in the same output: not retried.
run_plan "1:${RESOLVE_MSG}\n${SUM_MSG}"
check "(e) mixed resolve + checksum: exit 1" 1 "$rc"; check "(e) mixed: 1 attempt" 1 "$tries"
lacks "(e) mixed: no warning" "::warning::" "$out"
run_plan "1:${RESOLVE_MSG}\n${NOTFOUND_MSG}"
check "mixed resolve + 404: 1 attempt" 1 "$tries"

# A resolve failure, then a checksum mismatch on the retry: stops there.
run_plan "1:${RESOLVE_MSG}
9:${SUM_MSG}"
check "resolve then checksum: exit 9" 9 "$rc"; check "resolve then checksum: 2 attempts" 2 "$tries"

# A resolve error next to any other failure class: not retried.
for msg in 'ERROR: Error downloading [https://example.invalid/a.tar.gz]: GET returned 503 Service Unavailable' \
  'ERROR: upstream said 502 Bad Gateway' \
  'ERROR: java.net.SocketTimeoutException: Read timed out' \
  'ERROR: PKIX path building failed: unable to find valid certification path' \
  'ERROR: request failed with status code 401' \
  'fatal: Authentication failed for https://example.invalid/r.git/' \
  'git@example.invalid: Permission denied (publickey).' \
  "ERROR: no such target '//:nope': target 'nope' not declared in package ''" \
  'ERROR: MODULE.bazel.lock is no longer up-to-date because: the root module changed' \
  'ERROR: Error downloading [https://example.invalid/a.tar.gz]: something else went wrong' \
  'fatal: unable to access https://example.invalid/r.git/: The requested URL returned error: 403' \
  'ERROR: https://example.invalid/r: The requested URL returned error: 404' \
  "ERROR: module 'foo' version 1.0 not found in the registry" \
  'fatal: unable to access https://example.invalid/r.git/: The requested URL returned error: 404' \
  "fatal: repository 'https://example.invalid/r.git/' not found" \
  'remote: Repository not found.' \
  'fatal: not our ref 0123456789abcdef0123456789abcdef01234567' \
  'fatal: reference is not a tree: 0123456789abcdef0123456789abcdef01234567' \
  'fatal: unable to access https://example.invalid/r.git/: Could not resolve host: example.invalid' \
  "ERROR: An error occurred during the fetch of repository 'x': error running 'git fetch origin' while working with @x: exit 128"; do
  run_plan "1:${RESOLVE_MSG}\n${msg}"
  check "resolve + other, 1 attempt: ${msg:0:48}" 1 "$tries"
  check "resolve + other, rc kept: ${msg:0:48}" 1 "$rc"
done

# A resolve error only on a WARNING: line (a download Bazel recovered from
# through a mirror), then an unrelated failure: not retried. Also with color.
WARN_MSG='WARNING: Download from https://mirror.invalid/a.tar.gz failed: class com.google.devtools.build.lib.bazel.repository.downloader.UnrecoverableHttpException Unknown host: mirror.invalid'
run_plan "4:${WARN_MSG}\n${OTHER_MSG}"
check "warning-only resolve + other: exit 4" 4 "$rc"; check "warning-only resolve + other: 1 attempt" 1 "$tries"
run_plan "4:\033[35m${WARN_MSG}\033[0m\nERROR: Build did NOT complete successfully"
check "colored warning-only resolve: 1 attempt" 1 "$tries"

# A pure resolve failure next to benign lines (byte counts, target counts,
# the integrity hint, the generic build summary): retried.
run_plan "1:${WARN_MSG}\nINFO: 1,405 KiB downloaded; 403 MiB in cache\nINFO: Analyzed 400 Targets (12 packages loaded)\nDEBUG: Rule 'x' indicated that a canonical reproducible form can be obtained by modifying arguments integrity = \"sha256-abc=\"\n${RESOLVE_MSG}\nERROR: Build did NOT complete successfully
0:"
check "resolve + benign lines: exit 0" 0 "$rc"; check "resolve + benign lines: 2 attempts" 2 "$tries"

# TERM during the backoff: the helper ends at once with a failure status, its
# sleep is gone and the temp files are removed. 7331 s is a marker no other
# process uses; only the helper's own pid is signalled.
export FAKE_LOG="${WORK}/log" FAKE_PLAN="1:${RESOLVE_MSG}" RESOLVE_RETRY_SLEEPS="7331 7331" RUNNER_TEMP="${WORK}/sig"
mkdir -p "${RUNNER_TEMP}"
: > "${FAKE_LOG}"
bash "${SCRIPT}" "${WORK}/fake" fetch > "${WORK}/sig.out" 2>&1 &
pid=$!
i=0
while ! grep -q '::warning::' "${WORK}/sig.out" && [ "$i" -lt 100 ]; do sleep 0.1; i=$((i + 1)); done
sleep 0.2
kids="$(pgrep -P "$pid" | tr '\n' ' ')"
kill -TERM "$pid"
# A helper that defers the signal until its sleep ends would hang here: give
# it 5 s, then stop it and its own children (pids recorded above) for good.
i=0
while kill -0 "$pid" 2>/dev/null && [ "$i" -lt 50 ]; do sleep 0.1; i=$((i + 1)); done
if kill -0 "$pid" 2>/dev/null; then
  # shellcheck disable=SC2086 # a list of pids
  kill -KILL "$pid" ${kids} 2>/dev/null
fi
wait "$pid"
rc=$?
check "TERM in backoff: exit 143" 143 "$rc"
check "TERM in backoff: 1 attempt" 1 "$(wc -l < "${FAKE_LOG}" | tr -d ' ')"
check "TERM in backoff: temp files removed" 0 "$(find "${RUNNER_TEMP}" -type f | wc -l | tr -d ' ')"
# The helper's own children (its backoff sleep), by the pids recorded above.
alive=0
for k in ${kids}; do kill -0 "$k" 2>/dev/null && alive=$((alive + 1)); done
check "TERM in backoff: its sleep was recorded" yes "$([ -n "${kids}" ] && echo yes || echo no)"
check "TERM in backoff: its sleep is gone" 0 "$alive"
# Leave nothing behind if the helper did: only its own children, by pid.
# shellcheck disable=SC2086 # a list of pids
[ -z "${kids}" ] || kill ${kids} 2>/dev/null
export RESOLVE_RETRY_SLEEPS="0 0" RUNNER_TEMP="${WORK}"

# Success at once: one attempt; arguments are passed through.
run_plan "0:"
check "ok: exit 0" 0 "$rc"; check "ok: 1 attempt" 1 "$tries"
check "ok: arguments passed through" "call fetch //:target" "$(cat "${FAKE_LOG}")"

# No command: usage error.
bash "${SCRIPT}" >/dev/null 2>&1
check "usage: exit 2" 2 "$?"

# The temp file goes away.
left="$(find "${WORK}" -maxdepth 1 -name 'resolve-retry.*' | wc -l | tr -d ' ')"
check "temp file removed" 0 "$left"

if [ "$FAILS" -ne 0 ]; then echo "${FAILS} failure(s)"; exit 1; fi
echo "all ok"
