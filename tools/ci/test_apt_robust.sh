#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/apt-robust.sh (apt_update, apt_install). Hermetic: apt-get
# and sudo are shims on PATH, so nothing touches the host's apt. Each shim
# call takes the next scripted result ("<exit code> <output>") for its
# subcommand; once the script runs out, the call succeeds silently.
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
exec "$@"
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
chmod +x "$work/bin/sudo" "$work/bin/apt-get"
export PATH="$work/bin:$PATH" APT_SHIM_DIR="$work/shim"
export APT_RETRY_DELAY=0

# shellcheck source=tools/ci/apt-robust.sh
. "$script"

reset() { rm -rf "$APT_SHIM_DIR"; mkdir -p "$APT_SHIM_DIR"; : >"$APT_SHIM_DIR/calls"; }
calls() { grep -c "^$1 " "$APT_SHIM_DIR/calls" || true; }

# Messages as apt-get prints them (-qq).
stale_404='E: Failed to fetch http://security.ubuntu.com/ubuntu/libssl3t64_3.0.13-0ubuntu3.4_amd64.deb  404  Not Found [IP: 192.0.2.1 80]\nE: Unable to fetch some archives, maybe run apt-get update or try with --fix-missing?'
mirror_sync='E: Failed to fetch http://archive.ubuntu.com/ubuntu/dists/noble-updates/main/binary-amd64/Packages.xz  File has unexpected size (418244 != 418236). Mirror sync in progress? [IP: 192.0.2.1 80]\n   Hashes of expected file:\n    - Filesize:418236 [weak]\nE: Some index files failed to download. They have been ignored, or old ones used instead.'
# Per-item lines without the E:/W: summary, as a partial or unquiet log shows them.
hash_sum='Err:2 http://archive.ubuntu.com/ubuntu noble/InRelease\n  Hash Sum mismatch'
sync_only='Err:3 http://archive.ubuntu.com/ubuntu noble-updates/main amd64 Packages\n  File has unexpected size (418244 != 418236). Mirror sync in progress? [IP: 192.0.2.1 80]'
no_pkg='E: Unable to locate package no-such-package'
dpkg_err='dpkg: error processing package foo (--configure):\nE: Sub-process /usr/bin/dpkg returned an error code (1)'

# 1. install: a stale-index 404, then success after a fresh update.
reset
printf '100 %s\n' "$stale_404" >"$APT_SHIM_DIR/install.seq"
rc=0; out="$(APT_RETRY_ATTEMPTS=3 apt_install -qq age 2>&1)" || rc=$?
[ "$rc" -eq 0 ] || fail "transient 404 then success must exit 0, got $rc: $out"
[ "$(calls install)" -eq 2 ] || fail "transient 404: want 2 installs, got $(calls install)"
[ "$(calls update)" -eq 1 ] || fail "transient 404: want 1 update between the installs, got $(calls update)"
grep -q -- "install -y --no-install-recommends -qq age" "$APT_SHIM_DIR/calls" || fail "install args not passed through: $(cat "$APT_SHIM_DIR/calls")"
grep -q "refreshing the index" <<<"$out" || fail "no retry message: $out"

# 2. update: an archive mid-sync (exit 100), then success.
reset
printf '100 %s\n' "$mirror_sync" >"$APT_SHIM_DIR/update.seq"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
[ "$rc" -eq 0 ] || fail "mirror sync then success must exit 0, got $rc: $out"
[ "$(calls update)" -eq 2 ] || fail "mirror sync: want 2 updates, got $(calls update)"

# 3. update: a hash mismatch or mirror sync with exit 0 still counts as a
# failure.
for msg in "$hash_sum" "$sync_only"; do
  reset
  printf '0 %s\n' "$msg" >"$APT_SHIM_DIR/update.seq"
  rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
  [ "$rc" -eq 0 ] || fail "archive mid-sync then success must exit 0, got $rc: $out"
  [ "$(calls update)" -eq 2 ] || fail "archive mid-sync (exit 0): want 2 updates, got $(calls update): $msg"
done

# 4. install: a non-transient failure fails at once, no update, no retry.
for msg in "$no_pkg" "$dpkg_err"; do
  reset
  printf '100 %s\n' "$msg" >"$APT_SHIM_DIR/install.seq"
  rc=0; out="$(APT_RETRY_ATTEMPTS=4 apt_install no-such-package 2>&1)" || rc=$?
  [ "$rc" -eq 1 ] || fail "non-transient failure must exit 1, got $rc: $out"
  [ "$(calls install)" -eq 1 ] || fail "non-transient failure retried: $(calls install) installs"
  [ "$(calls update)" -eq 0 ] || fail "non-transient failure ran update"
  grep -q "not a transient" <<<"$out" || fail "no fail-fast message: $out"
done

# 5. install: attempts exhausted returns 1.
reset
printf '100 %s\n100 %s\n100 %s\n' "$stale_404" "$stale_404" "$stale_404" >"$APT_SHIM_DIR/install.seq"
rc=0; out="$(APT_RETRY_ATTEMPTS=3 apt_install age 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "exhausted install must exit 1, got $rc: $out"
[ "$(calls install)" -eq 3 ] || fail "exhausted install: want 3 installs, got $(calls install)"
[ "$(calls update)" -eq 2 ] || fail "exhausted install: want 2 updates, got $(calls update)"
grep -q "failed after 3 attempts" <<<"$out" || fail "no exhausted message: $out"

# 6. update: attempts exhausted returns 1.
reset
printf '100 %s\n100 %s\n' "$mirror_sync" "$mirror_sync" >"$APT_SHIM_DIR/update.seq"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_update 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "exhausted update must exit 1, got $rc: $out"

# 7. install: the refresh between attempts failing stops the retries.
reset
printf '100 %s\n' "$stale_404" >"$APT_SHIM_DIR/install.seq"
printf '100 %s\n100 %s\n' "$mirror_sync" "$mirror_sync" >"$APT_SHIM_DIR/update.seq"
rc=0; out="$(APT_RETRY_ATTEMPTS=2 apt_install age 2>&1)" || rc=$?
[ "$rc" -eq 1 ] || fail "failed refresh must exit 1, got $rc: $out"
[ "$(calls install)" -eq 1 ] || fail "failed refresh: install retried anyway"

# 8. usage: install without packages is a usage error, before any apt call.
reset
rc=0; bash "$script" install >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "install without packages must exit 2, got $rc"
rc=0; apt_install >/dev/null 2>&1 || rc=$?
[ "$rc" -eq 2 ] || fail "apt_install without packages must return 2, got $rc"
[ ! -s "$APT_SHIM_DIR/calls" ] || fail "usage error reached apt-get"

echo "PASS: apt-robust.sh"
