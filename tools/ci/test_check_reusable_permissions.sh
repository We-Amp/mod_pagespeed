#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for tools/ci/check_reusable_permissions.py: its built-in cases, then the
# command line (exit status, report line) on a tree shaped like the broken
# infra-classify pair and on the fixed split.
#
# Run: tools/ci/test_check_reusable_permissions.sh

set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${HERE}/check_reusable_permissions.py"
FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

if out=$(python3 -I "$CHECK" --self-test 2>&1); then pass "self-test"; else fail "self-test: $out"; fi

T="$(mktemp -d)"
trap 'rm -rf "$T"' EXIT
mkdir -p "$T/bad/.github/workflows" "$T/good/.github/workflows"
cat > "$T/bad/.github/workflows/caller.yml" <<'Y'
on: push
jobs:
  classify:
    permissions:
      actions: read
      contents: read
    uses: We-Amp/demo/.github/workflows/callee.yml@main
Y
cat > "$T/bad/.github/workflows/callee.yml" <<'Y'
on:
  workflow_call:
jobs:
  classify:
    runs-on: ubuntu-24.04
    steps:
      - run: true
  rerun:
    if: github.event_name == 'schedule'
    permissions:
      actions: write
    runs-on: ubuntu-24.04
    steps:
      - run: true
Y
cp "$T/bad/.github/workflows/caller.yml" "$T/good/.github/workflows/caller.yml"
cat > "$T/good/.github/workflows/callee.yml" <<'Y'
on:
  workflow_call:
jobs:
  classify:
    runs-on: ubuntu-24.04
    steps:
      - run: true
Y

if out=$(python3 -I "$CHECK" --repo We-Amp/demo "$T/bad" 2>&1); then
  fail "broken pair passed: $out"
elif printf '%s' "$out" | grep -qF 'caller.yml:classify -> .github/workflows/callee.yml:rerun: actions: asked write, allowed read'; then
  pass "broken pair fails with the GitHub-shaped report"
else
  fail "broken pair: wrong report: $out"
fi
if out=$(python3 -I "$CHECK" --repo We-Amp/demo "$T/good" 2>&1); then pass "fixed split passes"; else fail "fixed split rejected: $out"; fi

[ "$FAILS" -eq 0 ] || { echo "$FAILS failure(s)"; exit 1; }
echo "all checks passed"
