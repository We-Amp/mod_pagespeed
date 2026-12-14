#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Build the admin console SPA into a single index.html file.
# This script is run OUTSIDE of Bazel (before `bazel build`).
# The output dist/index.html is checked into the repo for hermeticity.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

# Console chrome derives from the product-facts single source (see
# sync-product-facts.sh); verify the checked-in facts copy is in sync before
# building so a stale copy cannot be baked into the bundle unnoticed.
bash "$SCRIPT_DIR/check-product-facts.sh"

# Ensure dependencies are installed
if [ ! -d "node_modules" ]; then
  echo "Installing dependencies..."
  # pnpm-lock.yaml is the only lock file; the pnpm version is pinned by the
  # packageManager field in package.json (`corepack enable` provides it).
  if ! command -v pnpm >/dev/null 2>&1; then
    echo "ERROR: pnpm not found; run 'corepack enable' first" >&2
    exit 1
  fi
  pnpm install --frozen-lockfile
fi

# Stamp the version into the SPA. Release builds set VITE_APP_VERSION
# explicitly (to the release tag, e.g. v1.1.0-beta.6) so the stamp is exact
# instead of being derived from `git describe` (which can produce a stale or
# `-dirty` stamp when the SPA is built on a working tree that doesn't exactly
# match a tag). For developer workflows we fall back to `git describe`, then
# to "dev" if we're outside a git checkout. Picked up by Vite via
# import.meta.env.VITE_APP_VERSION.
#
# "-dirty" is decided like `git describe --dirty` (tracked changes against
# HEAD), except that this script's own outputs do not count: rebuilding after
# a previous build left them modified would otherwise always stamp "-dirty".
# A "-dirty" bundle must not be committed (check-bundle-stamp.sh rejects it in
# CI); the build still runs, so the edit-build-test loop keeps working.
if [ -z "${VITE_APP_VERSION:-}" ]; then
  # Release commits carry both vX.Y.Z and module-vX.Y.Z; match the module tag
  # only (a deterministic pick) and strip the prefix, so the stamp reads vX.Y.Z.
  if VITE_APP_VERSION="$(git describe --tags --always --match 'module-v*' 2>/dev/null)"; then
    VITE_APP_VERSION="${VITE_APP_VERSION#module-}"
    if ! git diff --quiet HEAD -- ':/' \
        ":(exclude)admin_console.html" \
        ":(exclude)admin_console.html.srchash"; then
      VITE_APP_VERSION="${VITE_APP_VERSION}-dirty"
    fi
  else
    VITE_APP_VERSION=dev
  fi
fi
export VITE_APP_VERSION
echo "Stamping version: ${VITE_APP_VERSION}"
if [[ "$VITE_APP_VERSION" == *-dirty ]]; then
  cat >&2 <<'WARN'
################################################################################
WARNING: the working tree has uncommitted changes, so this bundle is stamped
"-dirty" and the console will show a "Development build" finding. Fine for
local testing, but do NOT commit this admin_console.html: CI rejects it
(check-bundle-stamp.sh). To produce a committable bundle:
  1. commit the console source changes (without the bundle);
  2. commit or stash everything else, so the tree is clean;
  3. re-run pagespeed/system/console/build.sh and commit
     admin_console.html + admin_console.html.srchash.
################################################################################
WARN
fi

echo "Building admin console SPA..."
npx vite build

# Verify output
if [ ! -f "dist/index.html" ]; then
  echo "ERROR: dist/index.html not produced" >&2
  exit 1
fi

SIZE=$(wc -c < dist/index.html)
echo "Built dist/index.html (${SIZE} bytes)"

# Copy to the checked-in location for Bazel
cp dist/index.html admin_console.html
echo "Copied to admin_console.html for Bazel embedding"

# Record a hash of the build-determining source so CI's drift-guard can detect
# a stale checked-in bundle without an (unreproducible) rebuild. The version
# stamp is intentionally excluded. See check-no-drift.sh.
bash "$SCRIPT_DIR/console-srchash.sh" > admin_console.html.srchash
echo "Wrote admin_console.html.srchash"
