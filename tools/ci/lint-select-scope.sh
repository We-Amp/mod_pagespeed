#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Decide what the PR-tier lint job lints: the clang-tidy scope and the
# clang-format scope. The job's "Compute lint scope" step runs this and appends
# its stdout to $GITHUB_ENV.
#
# Usage: lint-select-scope.sh <event> <changed-file> <diff-rc> <cc-out> <hdr-out> <fmt-out> <base>
#
#   event         the GitHub event name
#   changed-file  `git diff --no-renames --name-status` output for the pull
#                 request range (tab separated: status, path)
#   diff-rc       exit status of that git diff; non-zero means the changed set
#                 could not be computed
#   base          the base commit the diff was taken against; empty on a pull
#                 request or merge group means the changed set is unknown
#   cc-out        written: changed .cc files that clang-tidy lints directly
#   hdr-out       written: changed headers (expanded to the .cc files that
#                 include them by tools/ci/lint-scope-expand.sh)
#   fmt-out       written: changed C/C++ files for clang-format (the lint job
#                 intersects it with its own exclusion list)
#
# stdout (KEY=VALUE lines):
#   LINT_MODE     full | scoped | none   (clang-tidy)
#   FORMAT_MODE   full | changed         (clang-format)
#   LINT_NOTHING  true when there is nothing at all to lint
#
# Whole tree is the fail-safe: a push has no diff to read, an unknown event,
# a failed diff or a missing base commit lints everything, as does a change to
# a file that can move findings in any translation unit (LINT_TRIGGER_PATHS).
set -euo pipefail
# -e: a list or the stdout stream that cannot be written must fail the step, never
# print a verdict (LINT_NOTHING=true) the lists do not back.

EVENT="${1:?event required}"
CHANGED="${2:-}"
DIFF_RC="${3:-1}"
CC_OUT="${4:?cc output path required}"
HDR_OUT="${5:?header output path required}"
FMT_OUT="${6:?format output path required}"
BASE="${7-}"

# Paths whose change can only be proven by linting the whole tree: the
# clang-tidy configuration, the scope scripts and the compilation-database
# generator (a change to the lint's own plumbing can move findings in any
# translation unit), and the Bazel flag files the compilation database is
# generated under. The dev image recipes (docker/Dockerfile,
# docker/Dockerfile.lint) and MODULE.bazel are deliberately not listed: a
# whole-tree lint runs for well over an hour, which a hosted dependency-update
# pull request cannot afford inside the job timeout, and the nightly whole-tree
# lint is the backstop for them. Keep this list in one place;
# docs/ci/pipelines.md names it.
LINT_TRIGGER_PATHS='^(\.clang-tidy|tools/ci/lint-scope-expand\.sh|tools/ci/lint-select-scope\.sh|tools/gen_compilation_database\.py|pagespeed\.bazelrc|\.bazelrc)$'
# The lint image pins clang-format: an image change can change its output on
# files the pull request did not touch, so it formats the whole tree. It is not
# a clang-tidy trigger (see above).
FORMAT_TRIGGER_PATHS='^(\.clang-format|docker/Dockerfile|docker/Dockerfile\.lint|tools/ci/lint-format-select\.sh)$'

: > "${CC_OUT}"
: > "${HDR_OUT}"
: > "${FMT_OUT}"

emit() {
  echo "LINT_MODE=$1"
  echo "FORMAT_MODE=$2"
  echo "LINT_NOTHING=$3"
  echo "lint scope: event=${EVENT} tidy=$1 format=$2 changed .cc=$(wc -l < "${CC_OUT}" | tr -d ' ') headers=$(wc -l < "${HDR_OUT}" | tr -d ' ') format files=$(wc -l < "${FMT_OUT}" | tr -d ' ')" >&2
  [ "$3" != "true" ] || echo "lint scope: nothing to lint (no C/C++ source or header changed)" >&2
}

case "${EVENT}" in
  push)
    # The merge queue already linted the merged change and the whole-tree
    # clang-tidy runs in the nightly; clang-format stays whole tree.
    emit none full false
    exit 0
    ;;
  pull_request | merge_group) ;;
  *)
    # workflow_dispatch (release-candidate runs) and anything unknown.
    emit full full false
    exit 0
    ;;
esac

if [ "${DIFF_RC}" != "0" ] || [ -z "${BASE}" ] || [ -z "${CHANGED}" ] || [ ! -f "${CHANGED}" ]; then
  echo "lint scope: the changed set could not be computed; linting the whole tree" >&2
  emit full full false
  exit 0
fi

# --no-renames lists a rename as a delete of the old path plus an add of the
# new one, so the new path is linted and the old one is dropped with the other
# deletes.
ALL_PATHS=$(awk -F'\t' 'NF >= 2 {print $2}' "${CHANGED}")
LIVE_PATHS=$(awk -F'\t' 'NF >= 2 && $1 != "D" {print $2}' "${CHANGED}")

FORMAT_MODE=changed
# Here-strings, not a pipe into grep -q: under pipefail an early-exiting grep
# can make the writer die of SIGPIPE and the test read false (a missed trigger).
if grep -qE "${FORMAT_TRIGGER_PATHS}" <<< "${ALL_PATHS}"; then
  FORMAT_MODE=full
else
  printf '%s\n' "${LIVE_PATHS}" | grep -E '\.(cc|cpp|h|hpp)$' > "${FMT_OUT}" || true
fi

if grep -qE "${LINT_TRIGGER_PATHS}" <<< "${ALL_PATHS}"; then
  emit full "${FORMAT_MODE}" false
  exit 0
fi

# Deleted files are not lintable. Sources under the Envoy, IIS and Windows
# roots are not in the Linux compilation database (it is generated with those
# packages deleted), so they would lint nothing and exit 0; the expander drops
# them too. Keep in lockstep with lint-scope-expand.sh.
printf '%s\n' "${LIVE_PATHS}" \
  | grep -E '^(base|pagespeed|net)/.*\.cc$' \
  | grep -vE '^pagespeed/(envoy|iis|windows)/' \
  > "${CC_OUT}" || true
# Changed headers (any status but deleted). They are not lint targets
# themselves: the clang-tidy step expands them to the .cc files that include
# them.
printf '%s\n' "${LIVE_PATHS}" \
  | grep -E '^(base|pagespeed|net)/.*\.(h|hpp)$' \
  > "${HDR_OUT}" || true

TIDY=none
if [ -s "${CC_OUT}" ] || [ -s "${HDR_OUT}" ]; then TIDY=scoped; fi
NOTHING=false
if [ "${TIDY}" = none ] && [ "${FORMAT_MODE}" = changed ] && [ ! -s "${FMT_OUT}" ]; then NOTHING=true; fi
emit "${TIDY}" "${FORMAT_MODE}" "${NOTHING}"
