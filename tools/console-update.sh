#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Stop-gap helper: merge origin/master into the current branch and regenerate
# the committed console bundle when it conflicts.
#
# Two branches that both touch console sources always conflict on the generated
# pagespeed/system/console/admin_console.html and admin_console.html.srchash
# (the srchash is one line and the bundle embeds a `git describe` stamp). This
# script does the merge, takes master's copy of those two files, rebuilds the
# bundle with build.sh and commits the result. On a clean merge it rebuilds only
# when the committed srchash no longer matches the merged sources, so re-running
# it is a no-op. It is a MERGE, never a rebase:
# pushed history is not rewritten. It is not wired into CI.
#
# Usage: tools/console-update.sh
# Env:   CONSOLE_BUILD_CMD  override the build command (run from the console
#                           dir); default: pnpm install --frozen-lockfile, then
#                           build.sh.
set -euo pipefail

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
    (cd "$TOP/$CONSOLE_REL" && pnpm install --frozen-lockfile && bash ./build.sh)
  fi
}

# Rebuild on a clean tree and commit the bundle if it changed. The build stamps
# "-dirty" while a merge is in progress, so this only runs after the merge
# commit exists.
rebuild_and_commit() {
  local merged
  merged="$(git rev-parse --short HEAD)"
  if ! build_console; then
    echo "console-update: merge committed as $merged; build failed;" >&2
    echo "  restore with: git checkout -- $BUNDLE $SRCHASH" >&2
    echo "  then fix the build and re-run this script." >&2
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
if ! git merge --no-edit FETCH_HEAD; then
  [ -f "$(git rev-parse --git-path MERGE_HEAD)" ] \
    || die "merge did not start; see git's message above."
  conflicts="$(git diff --name-only --diff-filter=U)" || die "could not list conflicts."
  other="$(printf '%s\n' "$conflicts" | grep -vxF -e "$BUNDLE" -e "$SRCHASH" || true)"
  if [ -n "$other" ]; then
    echo "console-update: merge stopped with conflicts that need a manual resolution:" >&2
    printf '  %s\n' "$other" >&2
    echo "The merge is left in progress. Resolve them, 'git commit', then re-run this script" >&2
    echo "(it rebuilds the bundle if needed)." >&2
    exit 1
  fi
  echo "console-update: conflicts only in the generated console files; taking master's copies."
  git checkout --theirs -- "$BUNDLE" "$SRCHASH"
  git add -- "$BUNDLE" "$SRCHASH"
  git commit --no-edit -q
  rebuild_and_commit
else
  # Clean merge, fast-forward or already up to date: rebuild only when the
  # committed hash no longer matches the merged sources.
  expected="$(cat "$SRCHASH")"
  actual="$(bash "$CONSOLE_REL/console-srchash.sh")" || die "console-srchash.sh failed."
  if [ "$expected" != "$actual" ]; then
    echo "console-update: console sources changed; rebuilding."
    rebuild_and_commit
  else
    echo "console-update: bundle matches the merged sources; not rebuilding."
  fi
fi

echo "console-update: running the drift check."
if bash "$CONSOLE_REL/check-no-drift.sh"; then
  echo "console-update: drift check PASSED."
  echo "Next: push the branch; this is a new head."
else
  echo "console-update: drift check FAILED; see above." >&2
  exit 1
fi
