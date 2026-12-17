#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Helper for a snapshot refresh branch: merge origin/master into the current
# branch and rebuild the committed console bundle.
#
# Feature branches do not commit the generated
# pagespeed/system/console/admin_console.html and admin_console.html.srchash:
# CI builds the bundle from source, and the committed copy is a snapshot
# refreshed at each release freeze (see docs/ci/pipelines.md, "Admin console
# bundle"). This script merges master; if the merge conflicts only on those two
# files it takes master's copies. It then rebuilds with build.sh and commits
# only when the branch itself changes the two files relative to master (a
# snapshot refresh), and checks the result with check-no-drift.sh
# --require-fresh. On any other branch it rebuilds nothing and exits 0.
# Re-running it is a no-op. The detection compares the branch with master, so
# it cannot see a refresh once master's copies are merged in; when resuming a
# refresh (after a manual conflict resolution or a failed build), pass
# --refresh. It is a MERGE, never a rebase: pushed history is not rewritten.
# It is not wired into CI.
#
# Usage: tools/console-update.sh [--refresh]
#   --refresh  treat the branch as a snapshot refresh: rebuild, commit and run
#              check-no-drift.sh --require-fresh even if the branch does not
#              change the generated files relative to master.
# Env:   CONSOLE_BUILD_CMD  override the build command (run from the console
#                           dir); default: pnpm install --frozen-lockfile, then
#                           build.sh with no stamp variable set.
set -euo pipefail

usage() {
  sed -n '/^# Usage:/,/^# *build.sh with no stamp/s/^# \{0,1\}//p' "$0"
}

force_refresh=0
while [ $# -gt 0 ]; do
  case "$1" in
    --refresh) force_refresh=1 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "console-update: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
  shift
done

CONSOLE_REL="pagespeed/system/console"
BUNDLE="$CONSOLE_REL/admin_console.html"
SRCHASH="$CONSOLE_REL/admin_console.html.srchash"

TOP="$(git rev-parse --show-toplevel)"
cd "$TOP"

die() { echo "console-update: $*" >&2; exit 1; }

branch="$(git branch --show-current)"
[ -n "$branch" ] || die "not on a branch (detached HEAD); check out a branch first."
[ ! -f "$(git rev-parse --git-path MERGE_HEAD)" ] \
  || die "a merge is already in progress; finish or abort it first."
[ -z "$(git status --porcelain --untracked-files=no)" ] \
  || die "working tree is dirty; commit or discard your changes first."

build_console() {
  if [ -n "${CONSOLE_BUILD_CMD:-}" ]; then
    (cd "$TOP/$CONSOLE_REL" && bash -c "$CONSOLE_BUILD_CMD")
  else
    command -v pnpm >/dev/null 2>&1 || { echo "pnpm not found; run 'corepack enable' first." >&2; return 1; }
    # No stamp variable: a snapshot carries the default stamp "source".
    (cd "$TOP/$CONSOLE_REL" && unset VITE_APP_VERSION CONSOLE_VERSION_STAMP \
      && pnpm install --frozen-lockfile && bash ./build.sh)
  fi
}

# Rebuild and commit the bundle if it changed. Runs after the merge commit
# exists, so the rebuilt files are committed on their own.
rebuild_and_commit() {
  local merged
  merged="$(git rev-parse --short HEAD)"
  if ! build_console; then
    echo "console-update: merge committed as $merged; build failed;" >&2
    echo "  restore with: git checkout -- $BUNDLE $SRCHASH" >&2
    echo "  then fix the build and re-run: tools/console-update.sh --refresh" >&2
    exit 1
  fi
  if [ -n "$(git status --porcelain --untracked-files=no -- "$BUNDLE" "$SRCHASH")" ]; then
    git commit -q -m "chore(console): rebuild bundle after merging master" -- "$BUNDLE" "$SRCHASH"
    echo "console-update: committed rebuilt bundle."
  else
    echo "console-update: bundle already up to date."
  fi
}

git fetch origin master
master="$(git rev-parse FETCH_HEAD)"

# Decide before merging: does the branch itself change the snapshot relative
# to master (merge base to HEAD)? Only such a branch, a snapshot refresh,
# commits the bundle.
refresh=$force_refresh
rc=0
git diff --quiet "$master...HEAD" -- "$BUNDLE" "$SRCHASH" 2>/dev/null || rc=$?
case "$rc" in
  0) ;;
  1) refresh=1 ;;
  *) die "could not compare this branch with origin/master (git diff exit $rc; no merge base?)." ;;
esac

if ! git merge --no-edit FETCH_HEAD; then
  [ -f "$(git rev-parse --git-path MERGE_HEAD)" ] \
    || die "merge did not start; see git's message above."
  conflicts="$(git diff --name-only --diff-filter=U)" || die "could not list conflicts."
  other="$(printf '%s\n' "$conflicts" | grep -vxF -e "$BUNDLE" -e "$SRCHASH" || true)"
  if [ -n "$other" ]; then
    echo "console-update: merge stopped with conflicts that need a manual resolution:" >&2
    printf '  %s\n' "$other" >&2
    echo "The merge is left in progress. Resolve them and 'git commit'." >&2
    if [ "$refresh" = 1 ]; then
      echo "This branch refreshes the snapshot: then re-run: tools/console-update.sh --refresh" >&2
    else
      echo "Then re-run this script (with --refresh if this is a snapshot refresh)." >&2
    fi
    exit 1
  fi
  echo "console-update: conflicts only in the generated console files; taking master's copies."
  git checkout --theirs -- "$BUNDLE" "$SRCHASH"
  git add -- "$BUNDLE" "$SRCHASH"
  git commit --no-edit -q
fi

if [ "$refresh" != 1 ]; then
  echo "console-update: merged master. This branch does not change the console snapshot;"
  echo "  feature branches do not commit the bundle (CI builds it from source). Not rebuilding."
  echo "  (For a snapshot refresh, re-run with --refresh.)"
  exit 0
fi

echo "console-update: snapshot refresh branch; rebuilding the bundle."
rebuild_and_commit

echo "console-update: running the drift check (--require-fresh)."
if bash "$CONSOLE_REL/check-no-drift.sh" --require-fresh; then
  echo "console-update: drift check PASSED."
  echo "Next: push the branch; this is a new head."
else
  echo "console-update: drift check FAILED; see above." >&2
  exit 1
fi
