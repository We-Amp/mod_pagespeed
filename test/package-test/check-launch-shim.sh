#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Tests pagespeed-nginx-launch, the shim that starts the sidecar's nginx. Runs in
# a container, as its process 1 (check-sidecar-pair.sh starts it that way): the
# host app is usually process 1 there, and an orphan's parent becomes process 1.
#
# Usage: check-launch-shim.sh <pairdir>
set -u
V=PAGESPEED_LAUNCH_PARENT_PID
[ $$ = 1 ] || { echo "  >>> SHIM FAILED: this script must be process 1"; exit 1; }
D="$(mktemp -d)"; cp "$1/pagespeed-nginx-launch" "$D/shim" && chmod +x "$D/shim" || exit 1
export D V
rc=0

# check WHAT started|refused: judges $D/out. The program that the shim starts is
# env, so "started" shows its environment.
check() {
  local got=nothing
  grep -q "^MARK=1$" "$D/out" && got=started
  grep -q "parent already exited" "$D/out" && got=refused
  grep -q "^$V=" "$D/out" && got="started with $V in the environment"
  if [ "$got" = "$2" ]; then echo "    SHIM: $1: $got"; return; fi
  echo "  >>> SHIM FAILED: $1: expected $2, got $got"; sed "s/^/    /" "$D/out"; rc=1
}
export MARK=1

env "$V=1" "$D/shim" /usr/bin/env > "$D/out" 2>&1
check "the host is process 1" started

bash -c 'env "$V=$$" "$D/shim" /usr/bin/env; :' > "$D/out" 2>&1
check "the host is another process" started

"$D/shim" /usr/bin/env > "$D/out" 2>&1
check "no process id given, the parent is process 1" refused

# The host is gone before the shim runs: wait until process 1 is the parent.
cat > "$D/late" <<'LATE'
until grep -q "^PPid:[[:space:]]*1$" "/proc/$$/status"; do sleep 0.1; done
exec "$D/shim" /usr/bin/env
LATE
for given in yes no; do
  bash -c '[ "$1" = no ] || export "$V=$$"
           bash "$D/late" > "$D/out" 2>&1 & echo $! > "$D/pid"' host "$given"
  for _ in $(seq 100); do kill -0 "$(cat "$D/pid")" 2>/dev/null || break; sleep 0.1; done
  check "the host is gone (process id given: $given)" refused
done
exit "$rc"
