#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# Expand a PR's changed files into the set of translation units clang-tidy must
# lint.
#
# A changed .cc is its own TU. A changed header is not a TU at all, so it is
# resolved to the .cc files that include it DIRECTLY (a quoted include of its
# repo-relative path).
#
# Trade-off: the dependants of a changed header's own includers are not linted.
# A change to H can only be wrong in a dependant that sees H through another
# header M (M includes H, a .cc includes only M) if H's contract changed in a
# way the compiler accepts but clang-tidy would flag, and that .cc is not
# edited. The build and test jobs still compile and run every dependant, and
# the whole-tree clang-tidy in the nightly is the backstop. Following M
# transitively pulled in a large share of the tree for one header edit.
#
# Fail-safe for a header that NO .cc includes directly (it is reached only
# through other headers): that header alone is expanded transitively, through
# the headers that include it, until the .cc files are found. A changed header
# is therefore always linted through at least one translation unit.
#
# Run inside the lint container with cwd = the source tree. Prints one path per
# line on stdout, sorted and de-duplicated; prints nothing when the scope is
# empty (the caller must treat no-output as "skip clang-tidy", never as "lint
# everything").
#
# Usage: lint-scope-expand.sh <changed-cc-list> <changed-header-list>
#
# Most includes in this tree are repo-relative and quoted
# (#include "pagespeed/kernel/base/basictypes.h"), so a fixed-string grep for
# the quoted path is exact -- no basename ambiguity between same-named headers
# in different directories. Known gap: a same-directory include spelled by its
# bare name (the pagespeed/nginx headers do this, e.g. "ngx_fetch.h") never
# matches a repo-relative path, so a header only included that way has no
# includer here and its change lints no dependant.
#
# No mapfile / no `declare -A`: this must also run under the macOS system bash
# 3.2 that the local reproduction path uses.
set -uo pipefail

CC_LIST="${1:?changed .cc list required}"
HDR_LIST="${2:?changed header list required}"
ROOTS="base pagespeed net"

WORK=$(mktemp -d)
trap 'rm -rf "${WORK}"' EXIT

# grep exits 1 on "no match", which is a normal result here, not an error.
# Never let it terminate the script or poison the pipeline status.
includers() {
  grep -rlF --include="$2" "\"$1\"" ${ROOTS} 2>/dev/null || true
}

# A header with no direct .cc includer: follow it transitively through the
# headers that include it (fixpoint, cycle-safe) and print the .cc files that
# include any header in that closure.
transitive_includers() {
  : > "${WORK}/t_closure"
  printf '%s\n' "$1" > "${WORK}/t_frontier"
  while [ -s "${WORK}/t_frontier" ]; do
    : > "${WORK}/t_next"
    while read -r h; do
      [ -z "${h}" ] && continue
      grep -qxF "${h}" "${WORK}/t_closure" 2>/dev/null && continue
      printf '%s\n' "${h}" >> "${WORK}/t_closure"
      includers "${h}" "*.h"   >> "${WORK}/t_next"
      includers "${h}" "*.hpp" >> "${WORK}/t_next"
      includers "${h}" "*.cc"
    done < "${WORK}/t_frontier"
    sort -u "${WORK}/t_next" -o "${WORK}/t_next"
    mv "${WORK}/t_next" "${WORK}/t_frontier"
  done
}

# Drop TUs that are absent from the compilation database. compdb is generated
# for //pagespeed/... //net/... with --deleted_packages=pagespeed/envoy,
# pagespeed/iis,pagespeed/windows, so a target under those roots matches no
# compdb entry, lints nothing, and exits 0 -- a false green. Keep this list in
# lockstep with BAZEL_BUILD_OPTIONS in the CI workflow's lint job.
#
# An empty scope must emit NOTHING, not a blank line: a blank line would reach
# clang-tidy as an empty path argument and silently widen the lint.
# filter_tus reads TU paths on stdin and prints those that may be linted.
filter_tus() {
  grep -v '^[[:space:]]*$' 2>/dev/null \
  | grep -vE '^pagespeed/(envoy|iis|windows)/' \
  | sort -u > "${WORK}/f_in" || true
  cat "${WORK}/f_in"
}

# Seed with the changed .cc files (each is its own TU), then add the .cc files
# that include each changed header directly. "Has a direct includer" is decided
# AFTER the carve-out and database filter, so a header whose direct includers
# are all dropped still gets the transitive fallback.
: > "${WORK}/targets"
[ -s "${CC_LIST}" ] && filter_tus < "${CC_LIST}" >> "${WORK}/targets"
if [ -s "${HDR_LIST}" ]; then
  sort -u "${HDR_LIST}" > "${WORK}/headers"
  while read -r hdr; do
    [ -z "${hdr}" ] && continue
    includers "${hdr}" "*.cc" | filter_tus > "${WORK}/direct"
    if [ -s "${WORK}/direct" ]; then
      cat "${WORK}/direct" >> "${WORK}/targets"
    else
      transitive_includers "${hdr}" | filter_tus >> "${WORK}/targets"
    fi
  done < "${WORK}/headers"
fi

sort -u "${WORK}/targets"
