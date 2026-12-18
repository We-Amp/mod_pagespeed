#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Build the admin console SPA into a single index.html file.
# This script is run OUTSIDE of Bazel (before `bazel build`): Bazel embeds
# admin_console.html as a plain file, so no node is needed inside Bazel.
# CI runs it on every run and builds the module with that fresh bundle; the
# copy committed on master is a snapshot for builds from a git checkout,
# refreshed at each release freeze. Feature changes do not commit it.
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

# Stamp the version into the SPA (picked up by Vite via
# import.meta.env.VITE_APP_VERSION). The first of these that is set wins:
#
#   1. VITE_APP_VERSION: the exact stamp. The release lane sets it to the
#      release tag (e.g. v2.13.0), so a released console names its release.
#   2. CONSOLE_VERSION_STAMP: a literal stamp, or "describe" for a stamp from
#      `git describe` (see below).
#   3. Otherwise the fixed stamp "source". CI builds the bundle with it on
#      every run, and the snapshot committed on master carries it. It does not
#      change from commit to commit, so two branches that build the same
#      console source produce the same bundle.
#
# The "describe" stamp is for a developer who wants to see the commit in the
# console. It is decided like `git describe --dirty` (tracked changes against
# HEAD), except that this script's own outputs do not count: rebuilding after
# a previous build left them modified would otherwise always stamp "-dirty".
# Outside a git checkout it falls back to "dev". A "-dirty" bundle must not be
# committed (check-bundle-stamp.sh rejects it); the build still runs, so the
# edit-build-test loop keeps working.
if [ -z "${VITE_APP_VERSION:-}" ]; then
  stamp="${CONSOLE_VERSION_STAMP:-source}"
  if [ "$stamp" != "describe" ]; then
    VITE_APP_VERSION="$stamp"
  # Release commits carry both vX.Y.Z and module-vX.Y.Z; match the module tag
  # only (a deterministic pick) and strip the prefix, so the stamp reads vX.Y.Z.
  elif VITE_APP_VERSION="$(git describe --tags --always --match 'module-v*' 2>/dev/null)"; then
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
(check-bundle-stamp.sh). Feature changes do not commit the bundle at all;
the snapshot refresh builds it with the default "source" stamp.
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
