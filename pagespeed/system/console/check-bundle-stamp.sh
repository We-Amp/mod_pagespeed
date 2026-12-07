#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Stamp guard: reject a committed admin_console.html whose version stamp ends
# in "-dirty".
#
# Why: build.sh stamps VITE_APP_VERSION from `git describe --dirty`, and Vite
# inlines it into the bundle as a string literal. A bundle built from a tree
# with uncommitted changes carries a "<describe>-dirty" stamp; the Overview
# then raises its "Development build" finding (alert-dirty-build) for every
# user, and the mocked Playwright e2e suite fails. check-no-drift.sh cannot
# catch this: the source hash deliberately excludes the stamp.
#
# How: the stamp is a literal like "v2.11.0-9-g357ac07-dirty". Match "-dirty"
# right before a closing quote and right after a stamp character. The bundle's
# own isDirtyBuild() check, .endsWith("-dirty"), has a quote before "-dirty",
# so it does not match.
#
# Usage: check-bundle-stamp.sh [BUNDLE]   (default: admin_console.html here)
#        check-bundle-stamp.sh --self-test
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

DIRTY_RE="[A-Za-z0-9._+/-]*[A-Za-z0-9._+]-dirty[\"'\`]"

check() {
  local bundle="$1"
  if [ ! -f "$bundle" ]; then
    echo "::error::$bundle is missing."
    return 1
  fi
  local stamps
  stamps="$(grep -oE "$DIRTY_RE" "$bundle" | sed "s/.$//" | sort -u || true)"
  if [ -n "$stamps" ]; then
    echo "::error::admin_console.html carries a '-dirty' version stamp."
    echo "It was built by build.sh from a working tree with uncommitted"
    echo "changes, so the console shows a 'Development build' finding."
    echo "  found: $(echo "$stamps" | paste -sd ' ' -)"
    echo "To fix:"
    echo "  1. Commit the console source changes first (without the bundle)."
    echo "  2. Make the tree clean: commit or stash everything else."
    echo "  3. Run 'pagespeed/system/console/build.sh' and commit the rebuilt"
    echo "     admin_console.html + admin_console.html.srchash."
    return 1
  fi
  echo "OK: admin_console.html version stamp is not -dirty."
}

self_test() {
  local tmp fails=0
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' RETURN

  expect() {  # expect <pass|fail> <name> <content>
    printf '%s' "$3" > "$tmp/b.html"
    local got=pass
    check "$tmp/b.html" > /dev/null || got=fail
    if [ "$got" != "$1" ]; then
      echo "FAIL: $2 (expected $1, got $got)"
      fails=$((fails + 1))
    else
      echo "ok: $2"
    fi
  }

  expect pass "clean describe stamp" 'const a="v2.11.0-9-g357ac07";'
  expect pass "isDirtyBuild literal" 'function nm(e){return e.trim().endsWith("-dirty")}'
  expect pass "single-quoted isDirtyBuild literal" "x.endsWith('-dirty')"
  expect pass "dev fallback" 'const a="dev";'
  expect fail "dirty describe stamp" 'const a="v2.11.0-9-g357ac07-dirty";'
  expect fail "dirty bare-hash stamp" 'const a="357ac07-dirty";'
  expect fail "dirty tag stamp" "const a='v1.16.0-dirty';"
  expect fail "dirty stamp in template literal" 'const a=`v1.16.0-3-gabc-dirty`;'
  expect fail "dirty stamp folded into a string" 'const a="Version v1.16.0-dirty";'
  rm -f "$tmp/b.html"
  local got=pass
  check "$tmp/b.html" > /dev/null || got=fail
  if [ "$got" = fail ]; then
    echo "ok: missing bundle"
  else
    echo "FAIL: missing bundle (expected fail, got pass)"
    fails=$((fails + 1))
  fi

  if [ "$fails" -ne 0 ]; then
    echo "self-test: $fails failure(s)"
    return 1
  fi
  echo "self-test: all passed"
}

if [ "${1:-}" = "--self-test" ]; then
  self_test
else
  check "${1:-$SCRIPT_DIR/admin_console.html}"
fi
