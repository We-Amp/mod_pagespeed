#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/apt-robust.sh (apt_update, apt_install, the CLI). Hermetic:
# apt-get, sudo, id and sleep are shims on PATH, so nothing touches the host's
# apt and nothing waits. Each apt-get shim call takes the next scripted result
# ("<exit code> <output>") for its subcommand; once the script runs out, the
# call succeeds silently. Every alternative of APT_ROBUST_TRANSIENT_RE has a
# case of its own here, so dropping any one of them fails this test.
#
# Run: tools/ci/test_apt_robust.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
script="$here/apt-robust.sh"
work="$(mktemp -d)"
trap 'rm -rf "$work"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

mkdir -p "$work/bin"
cat >"$work/bin/sudo" <<'EOF'
#!/usr/bin/env bash
# The setup's config write is recorded, not done.
if [ "$1" = tee ]; then echo "tee $2" >>"$APT_SHIM_DIR/calls"; cat >/dev/null; exit 0; fi
exec "$@"
EOF
cat >"$work/bin/id" <<'EOF'
#!/usr/bin/env bash
echo 1000
EOF
cat >"$work/bin/sleep" <<'EOF'
#!/usr/bin/env bash
echo "$1" >>"$APT_SHIM_DIR/sleeps"
EOF
cat >"$work/bin/apt-get" <<'EOF'
#!/usr/bin/env bash
sub=""
for a in "$@"; do
  case "$a" in update|install) sub="$a"; break ;; esac
done
[ -n "$sub" ] || { echo "apt-get shim: no subcommand in: $*" >&2; exit 99; }
echo "$sub $*" >>"$APT_SHIM_DIR/calls"
seq="$APT_SHIM_DIR/$sub.seq"
[ -s "$seq" ] || exit 0
line="$(head -n 1 "$seq")"
tail -n +2 "$seq" >"$seq.tmp" && mv "$seq.tmp" "$seq"
printf '%b\n' "${line#* }"
exit "${line%% *}"
EOF
chmod +x "$work/bin/"*
export PATH="$work/bin:$PATH" APT_SHIM_DIR="$work/shim"
export APT_RETRY_DELAY=0
unset UBUNTU_MIRROR

# shellcheck source=tools/ci/apt-robust.sh
. "$script"

reset() { rm -rf "$APT_SHIM_DIR"; mkdir -p "$APT_SHIM_DIR"; : >"$APT_SHIM_DIR/calls"; }
calls() { grep -c "^$1 " "$APT_SHIM_DIR/calls" || true; }
script_for() { # update|install exit-code message...: one scripted result per message
  local sub="$1" code="$2" m
  shift 2
  for m in "$@"; do printf '%s %s\n' "$code" "$m" >>"$APT_SHIM_DIR/$sub.seq"; done
}

# Messages as apt-get prints them. The first two are realistic full outputs;
# the rest carry one transient pattern each.
stale_404='E: Failed to fetch http://security.ubuntu.com/ubuntu/libssl3t64_3.0.13-0ubuntu3.4_amd64.deb  404  Not Found [IP: 192.0.2.1 80]\nE: Unable to fetch some archives, maybe run apt-get update or try with --fix-missing?'
mirror_sync='E: Failed to fetch http://archive.ubuntu.com/ubuntu/dists/noble-updates/main/binary-amd64/Packages.xz  File has unexpected size (418244 != 418236). Mirror sync in progress? [IP: 192.0.2.1 80]\n   Hashes of expected file:\n    - Filesize:418236 [weak]\nE: Some index files failed to download. They have been ignored, or old ones used instead.'
only_failed_fetch='W: Failed to fetch http://archive.ubuntu.com/ubuntu/dists/noble/InRelease  Connection failed [IP: 192.0.2.1 80]'
only_index_failed='W: Some index files failed to download. They have been ignored, or old ones used instead.'
only_unable_archives='E: Unable to fetch some archives, maybe run apt-get update or try with --fix-missing?'
only_404='Err:5 http://security.ubuntu.com/ubuntu noble-security/main amd64 libssl3t64 amd64 3.0.13-0ubuntu3.4\n  404  Not Found [IP: 192.0.2.1 80]'
only_hash='Err:2 http://archive.ubuntu.com/ubuntu noble/InRelease\n  Hash Sum mismatch'
only_size='Err:3 http://archive.ubuntu.com/ubuntu noble-updates/main amd64 Packages\n  File has unexpected size (418244 != 418236). [IP: 192.0.2.1 80]'
only_sync='Err:3 http://archive.ubuntu.com/ubuntu noble-updates/main amd64 Packages\n  Mirror sync in progress? [IP: 192.0.2.1 80]'
only_dns='Err:1 http://archive.ubuntu.com/ubuntu noble InRelease\n  Temporary failure resolving archive.ubuntu.com'
only_lock='E: Could not get lock /var/lib/dpkg/lock-frontend. It is held by process 4242 (apt-get)'
only_frontend='E: Unable to acquire the dpkg frontend lock (/var/lib/dpkg/lock-frontend), is another process using it?'
no_pkg='E: Unable to locate package no-such-package'
dpkg_err='dpkg: error processing package foo (--configure):\nE: Sub-process /usr/bin/dpkg returned an error code (1)'

# 1. install: a stale-index 404, then success after a fresh update; the exact
# command lines.
reset
script_for install 100 "$stale_404"
rc=0; out="$(APT_RETRY_ATTEMPTS=3 apt_install -qq age 2>&1)" || rc=$?
[ "$rc" -eq 0 ] || fail "transient 404 then success must exit 0, got $rc: $out"
[ "$(calls install)" -eq 2 ] || fail "transient 404: want 2 installs, got $(calls install)"
[ "$(calls update)" -eq 1 ] || fail "transient 404: want 1 update between the installs, got $(calls update)"
grep -qFx -- "install -o DPkg::Lock::Timeout=120 install -y --no-install-recommends -qq age" "$APT_SHIM_DIR/calls" \
  || fail "install command line: $(cat "$APT_SHIM_DIR/calls")"
grep -qFx -- "update -qq -o DPkg::Lock::Timeout=120 update" "$APT_SHIM_DIR/calls" \
  || fail "update command line: $(cat "$APT_SHIM_DIR/calls")"
grep -q "refreshing the index" <<<"$out" || fail "no retry message: $out"
grep -q "Unable to fetch some archives" <<<"$out" || fail "the failed run's output is not shown: $out"

# 2. update: an archive mid-sync (exit 100), then success.
reset
script_for update 100 "$mirror_sync"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
[ "$rc" -eq 0 ] || fail "mirror sync then success must exit 0, got $rc: $out"
[ "$(calls update)" -eq 2 ] || fail "mirror sync: want 2 updates, got $(calls update)"

# 3. update: each transient message, with exit 0, is still retried.
for msg in "$only_failed_fetch" "$only_index_failed" "$only_hash" "$only_size" "$only_sync" "$only_dns"; do
  reset
  script_for update 0 "$msg"
  rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
  [ "$rc" -eq 0 ] || fail "update: transient then success must exit 0, got $rc: $out"
  [ "$(calls update)" -eq 2 ] || fail "update: not retried on: $msg"
done

# 4. install: each transient message (exit 100) is retried after a refresh.
for msg in "$only_unable_archives" "$only_404" "$only_lock" "$only_frontend" "$only_dns" "$only_hash"; do
  reset
  script_for install 100 "$msg"
  rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_install age 2>&1)" || rc=$?
  [ "$rc" -eq 0 ] || fail "install: transient then success must exit 0, got $rc: $out"
  [ "$(calls install)" -eq 2 ] || fail "install: not retried on: $msg"
  [ "$(calls update)" -eq 1 ] || fail "install: no refresh before the retry on: $msg"
done

# 5. install: a non-transient failure fails at once, no update, no retry.
for msg in "$no_pkg" "$dpkg_err"; do
  reset
  script_for install 100 "$msg"
  rc=0; out="$(APT_RETRY_ATTEMPTS=4 apt_install no-such-package 2>&1)" || rc=$?
  [ "$rc" -eq 1 ] || fail "non-transient failure must exit 1, got $rc: $out"
  [ "$(calls install)" -eq 1 ] || fail "non-transient failure retried: $(calls install) installs"
  [ "$(calls update)" -eq 0 ] || fail "non-transient failure ran update"
  grep -q "not a transient" <<<"$out" || fail "no fail-fast message: $out"
done

# 6. install: attempts exhausted returns 1; the delays follow APT_RETRY_DELAY
# in order and the last one repeats.
reset
script_for install 100 "$stale_404" "$stale_404" "$stale_404" "$stale_404"
rc=0; out="$(APT_RETRY_ATTEMPTS=4 APT_RETRY_DELAY="1 2" apt_install age 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "exhausted install must exit 1, got $rc: $out"
[ "$(calls install)" -eq 4 ] || fail "exhausted install: want 4 installs, got $(calls install)"
[ "$(calls update)" -eq 3 ] || fail "exhausted install: want 3 updates, got $(calls update)"
[ "$(tr '\n' ' ' <"$APT_SHIM_DIR/sleeps")" = "1 2 2 " ] || fail "delays: want '1 2 2 ', got '$(tr '\n' ' ' <"$APT_SHIM_DIR/sleeps")'"
grep -q "failed after 4 attempts" <<<"$out" || fail "no exhausted message: $out"

# 7. update: attempts exhausted returns 1.
reset
script_for update 100 "$mirror_sync" "$mirror_sync"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "exhausted update must exit 1, got $rc: $out"

# 8. install: the refresh between attempts failing stops the retries.
reset
script_for install 100 "$stale_404"
script_for update 100 "$mirror_sync" "$mirror_sync"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_install age 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "failed refresh must exit 1, got $rc: $out"
[ "$(calls install)" -eq 1 ] || fail "failed refresh: install retried anyway"

# 9. Sourcing leaves the caller's shell options alone, and a failure inside
# does not end a caller that runs under set -e and pipefail.
reset
script_for install 100 "$no_pkg"
opts_before="$-:$(shopt -po pipefail)"
rc=0; apt_install x >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 1 ] || fail "set -e caller: want 1, got $rc"
[ "$-:$(shopt -po pipefail)" = "$opts_before" ] || fail "apt_install changed the shell options"

# 10. CLI: install runs the setup (the retry config) before the install;
# install without packages is a usage error before any apt call.
reset
rc=0; out="$(bash "$script" install -qq age 2>&1)" || rc=$?
[ "$rc" -eq 0 ] || fail "CLI install must exit 0, got $rc: $out"
[ "$(head -n 1 "$APT_SHIM_DIR/calls")" = "tee /etc/apt/apt.conf.d/80-ci-retries" ] \
  || fail "CLI install must run the setup first: $(cat "$APT_SHIM_DIR/calls")"
[ "$(calls install)" -eq 1 ] || fail "CLI install did not install"
reset
rc=0; bash "$script" install >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "install without packages must exit 2, got $rc"
rc=0; apt_install >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "apt_install without packages must return 2, got $rc"
[ ! -s "$APT_SHIM_DIR/calls" ] || fail "usage error reached apt-get or the setup"

echo "PASS: apt-robust.sh"
