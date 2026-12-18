#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Drift-guard for the committed admin console snapshot.
#
# Background: Bazel embeds pagespeed/system/console/admin_console.html as a
# plain file (genrule -> data2c). CI builds that file from source on every run
# (the console-bundle job) and builds the module with the fresh copy; the
# release lane rebuilds it with the release version. The copy committed on
# master is a snapshot for builds from a git checkout. Feature changes do not
# commit it: the snapshot is refreshed by a `chore(console): refresh bundle
# snapshot` change at each release freeze, so between freezes it lags the
# source by design.
#
# How: compare a SHA-256 over the build-determining source (console-srchash.sh)
# against the committed admin_console.html.srchash that build.sh writes. This is
# deterministic, unlike rebuilding and byte-comparing the minified bundle.
#
# Modes:
#   (default)        advisory. A snapshot that lags its source is a
#                    ::warning:: and exit 0. Still blocking: a "-dirty" stamp
#                    (check-bundle-stamp.sh), product facts out of sync with
#                    their canonical source (check-product-facts.sh), and a
#                    missing srchash file.
#   --changed-from F also warn when the file list F (one repository-relative
#                    path per line, as the pull request guards collect it)
#                    names the bundle or its srchash: feature changes should
#                    not commit them.
#   --require-fresh  blocking, for the release-readiness audit and the release
#                    lane: the snapshot must match the source hash and carry
#                    the fixed "source" stamp (no release, `git describe` or
#                    "-dirty" stamp).
#   --self-test      run the fixtures below.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"

SENTINEL="admin_console.html.srchash"
BUNDLE_PATHS="pagespeed/system/console/admin_console.html pagespeed/system/console/admin_console.html.srchash"

run_check() {
  local require_fresh="$1" changed_from="$2"
  cd "$SCRIPT_DIR"

  # The source hash deliberately ignores the version stamp, so a bundle built
  # from a dirty tree (stamp "...-dirty") passes the hash check below while
  # the console shows a "Development build" finding. Reject it here; at
  # release also reject any stamp other than the fixed one.
  if [ "$require_fresh" = 1 ]; then
    bash "$SCRIPT_DIR/check-bundle-stamp.sh" --require-fixed
  else
    bash "$SCRIPT_DIR/check-bundle-stamp.sh"
  fi

  # The synced product-facts copy has its own drift guard against the
  # canonical source; run it first so a stale facts copy is reported as such
  # rather than surfacing later as an opaque srchash mismatch.
  bash "$SCRIPT_DIR/check-product-facts.sh"

  if [ -n "$changed_from" ]; then
    if [ ! -f "$changed_from" ]; then
      echo "::error::--changed-from file not found: $changed_from"
      return 1
    fi
    local p
    for p in $BUNDLE_PATHS; do
      if grep -qxF "$p" "$changed_from"; then
        echo "::warning file=$p::This change edits $p. Feature changes should not commit the console bundle or its srchash: CI builds the bundle from source on every run. Only the snapshot refresh at a release freeze commits them."
      fi
    done
  fi

  if [ ! -f "$SENTINEL" ]; then
    echo "::error::$SENTINEL is missing. Run 'pagespeed/system/console/build.sh' and commit it."
    return 1
  fi

  local expected actual
  expected="$(cat "$SENTINEL")"
  actual="$(bash console-srchash.sh)"

  if [ "$expected" != "$actual" ]; then
    if [ "$require_fresh" = 1 ]; then
      echo "::error::the committed admin_console.html snapshot is STALE relative to the console source."
      echo "A release needs a fresh snapshot. Refresh it: run"
      echo "'pagespeed/system/console/build.sh' (default \"source\" stamp) on a clean"
      echo "tree and commit admin_console.html + admin_console.html.srchash in a"
      echo "'chore(console): refresh bundle snapshot' change."
      echo "  committed source hash: $expected"
      echo "  current  source hash:  $actual"
      return 1
    fi
    echo "::warning::the committed admin_console.html snapshot lags the console source (advisory). CI builds and tests the bundle from source; the snapshot is refreshed at the next release freeze. Committed source hash $expected, current $actual."
    return 0
  fi

  echo "OK: admin_console.html source hash matches ($actual)."
}

self_test() {
  local tmp fails=0
  tmp="$(mktemp -d)"
  trap 'rm -rf "$tmp"' RETURN

  local f
  for f in check-no-drift.sh check-bundle-stamp.sh check-product-facts.sh console-srchash.sh; do
    cp "$SCRIPT_DIR/$f" "$tmp/$f"
  done
  mkdir -p "$tmp/src/lib/data"
  echo 'export const FACTS = 1;' > "$tmp/src/lib/data/product-facts.mjs"
  cp "$tmp/src/lib/data/product-facts.mjs" "$tmp/canonical-facts.mjs"
  echo '{"name":"fixture"}' > "$tmp/package.json"
  echo 'export const x = 1;' > "$tmp/src/main.ts"
  local fresh_hash
  fresh_hash="$(bash "$tmp/console-srchash.sh")"

  # setup <stamp> <srchash: fresh|stale|missing>
  setup() {
    printf 'const a="%s";x.endsWith("-dirty")' "$1" > "$tmp/admin_console.html"
    case "$2" in
      fresh) echo "$fresh_hash" > "$tmp/$SENTINEL" ;;
      stale) echo "0000000000000000000000000000000000000000000000000000000000000000" > "$tmp/$SENTINEL" ;;
      missing) rm -f "$tmp/$SENTINEL" ;;
    esac
  }
  # expect <pass|fail> <name> <output must match ERE, or ""> <args...>
  expect() {
    local want="$1" name="$2" pattern="$3"
    shift 3
    local out got=pass
    out="$(env -u CI PRODUCT_FACTS_SOURCE="$tmp/canonical-facts.mjs" \
      bash "$tmp/check-no-drift.sh" "$@" 2>&1)" || got=fail
    if [ "$got" != "$want" ]; then
      echo "FAIL: $name (expected $want, got $got)"
      echo "$out" | sed 's/^/    /'
      fails=$((fails + 1))
    elif [ -n "$pattern" ] && ! grep -qE -- "$pattern" <<<"$out"; then
      echo "FAIL: $name (output does not match /$pattern/)"
      echo "$out" | sed 's/^/    /'
      fails=$((fails + 1))
    else
      echo "ok: $name"
    fi
  }

  setup source fresh
  expect pass "advisory: fresh snapshot" '^OK: admin_console.html source hash matches'
  expect pass "require-fresh: fresh snapshot, source stamp" '^OK: admin_console.html source hash matches' --require-fresh

  setup source stale
  expect pass "advisory: stale snapshot is a warning" '^::warning::.*lags the console source'
  expect fail "require-fresh: stale snapshot" '^::error::.*STALE' --require-fresh

  setup v2.12.0-73-g3ed44f2ed fresh
  expect pass "advisory: describe stamp" ''
  expect fail "require-fresh: describe stamp" 'not the fixed "source" stamp' --require-fresh

  setup v2.13.0 fresh
  expect fail "require-fresh: release stamp" 'not the fixed "source" stamp' --require-fresh

  setup v2.12.0-73-g3ed44f2ed-dirty fresh
  expect fail "advisory: dirty stamp still blocks" "'-dirty' version stamp"
  expect fail "require-fresh: dirty stamp" "'-dirty' version stamp" --require-fresh

  setup source missing
  expect fail "advisory: missing srchash" "srchash is missing"
  expect fail "require-fresh: missing srchash" "srchash is missing" --require-fresh

  setup source fresh
  printf '%s\n' docs/x.md pagespeed/system/console/src/App.svelte > "$tmp/files-src.txt"
  printf '%s\n' pagespeed/system/console/src/App.svelte pagespeed/system/console/admin_console.html > "$tmp/files-bundle.txt"
  printf '%s\n' pagespeed/system/console/admin_console.html.srchash > "$tmp/files-srchash.txt"
  expect pass "changed-from: source only, no edit warning" '^OK:' --changed-from "$tmp/files-src.txt"
  local out
  out="$(env -u CI PRODUCT_FACTS_SOURCE="$tmp/canonical-facts.mjs" \
    bash "$tmp/check-no-drift.sh" --changed-from "$tmp/files-src.txt" 2>&1 || true)"
  if grep -q "should not commit" <<<"$out"; then
    echo "FAIL: changed-from: source only warned about a bundle edit"
    fails=$((fails + 1))
  else
    echo "ok: changed-from: source only has no bundle-edit warning"
  fi
  expect pass "changed-from: bundle edited warns" '^::warning file=pagespeed/system/console/admin_console.html::.*should not commit' --changed-from "$tmp/files-bundle.txt"
  expect pass "changed-from: srchash edited warns" '^::warning file=pagespeed/system/console/admin_console.html.srchash::' --changed-from "$tmp/files-srchash.txt"
  expect fail "changed-from: missing list file" 'not found' --changed-from "$tmp/no-such-file.txt"

  setup source stale
  expect pass "changed-from + stale: both warnings, exit 0" 'lags the console source' --changed-from "$tmp/files-bundle.txt"

  expect fail "unknown option" 'unknown option' --bogus
  expect fail "changed-from without a file is a usage error" '--changed-from needs a file' --changed-from

  # Product facts that drifted from their canonical file still fail in the
  # advisory (default) mode: only a lagging snapshot is advisory.
  setup source fresh
  echo 'export const FACTS = 2;' > "$tmp/canonical-facts.mjs"
  expect fail "advisory: product-facts drift still blocks" 'product-facts.mjs and the canonical'
  expect fail "require-fresh: product-facts drift blocks" 'product-facts.mjs and the canonical' --require-fresh
  cp "$tmp/src/lib/data/product-facts.mjs" "$tmp/canonical-facts.mjs"

  if [ "$fails" -ne 0 ]; then
    echo "self-test: $fails failure(s)"
    return 1
  fi
  echo "self-test: all passed"
}

require_fresh=0
changed_from=""
while [ $# -gt 0 ]; do
  case "$1" in
    --self-test) self_test; exit $? ;;
    --require-fresh) require_fresh=1 ;;
    --changed-from)
      [ $# -ge 2 ] || { echo "::error::--changed-from needs a file"; exit 2; }
      changed_from="$2"
      case "$changed_from" in /*) ;; *) changed_from="$PWD/$changed_from" ;; esac
      shift
      ;;
    *) echo "::error::check-no-drift.sh: unknown option '$1'"; exit 2 ;;
  esac
  shift
done
run_check "$require_fresh" "$changed_from"
