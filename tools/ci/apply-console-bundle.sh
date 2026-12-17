#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Put the admin console bundle that this run's console-bundle job built from
# source in place of the committed snapshot, before Bazel embeds it or a
# browser test loads it (docs/ci/pipelines.md, "Admin console bundle").
#
# Usage: tools/ci/apply-console-bundle.sh <artifact dir> [tree root]
#
# Fails closed: the artifact directory must hold a non-empty
# admin_console.html and an admin_console.html.srchash, and the srchash must
# equal the source hash of the tree being built, so a bundle built from other
# sources is never embedded. The tree root defaults to the repository this
# script lives in.
#
# Run: tools/ci/apply-console-bundle.sh --self-test
set -euo pipefail

apply() {
  local art="$1" root="$2"
  local console="${root}/pagespeed/system/console"
  local f
  for f in admin_console.html admin_console.html.srchash; do
    if [ ! -s "${art}/${f}" ]; then
      echo "::error::the console-bundle artifact has no ${f} (looked in ${art}); the console-bundle job must succeed first"
      return 1
    fi
  done
  if [ ! -d "${console}" ]; then
    echo "::error::no console directory at ${console}"
    return 1
  fi
  local built want
  built="$(tr -d '[:space:]' < "${art}/admin_console.html.srchash")"
  want="$(bash "${console}/console-srchash.sh")"
  if [ "${built}" != "${want}" ]; then
    echo "::error::the console-bundle artifact was built from other console sources (source hash ${built}, this tree ${want})"
    return 1
  fi
  cp "${art}/admin_console.html" "${console}/admin_console.html"
  cp "${art}/admin_console.html.srchash" "${console}/admin_console.html.srchash"
  echo "admin console bundle from this run's console-bundle job in place ($(wc -c < "${console}/admin_console.html" | tr -d ' ') bytes, source hash ${built})"
}

self_test() {
  local tmp fails=0
  tmp="$(mktemp -d)"
  trap 'rm -rf "${tmp}"' RETURN
  local here
  here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
  mkdir -p "${tmp}/tree/pagespeed/system/console/src" "${tmp}/art"
  cp "${here}/../../pagespeed/system/console/console-srchash.sh" "${tmp}/tree/pagespeed/system/console/"
  echo 'export const x = 1;' > "${tmp}/tree/pagespeed/system/console/src/main.ts"
  echo 'committed' > "${tmp}/tree/pagespeed/system/console/admin_console.html"
  echo 'old' > "${tmp}/tree/pagespeed/system/console/admin_console.html.srchash"
  local hash
  hash="$(bash "${tmp}/tree/pagespeed/system/console/console-srchash.sh")"

  check() {  # check <pass|fail> <name>
    local got=pass
    apply "${tmp}/art" "${tmp}/tree" > /dev/null 2>&1 || got=fail
    if [ "${got}" != "$1" ]; then
      echo "FAIL: $2 (expected $1, got ${got})"
      fails=$((fails + 1))
    else
      echo "ok: $2"
    fi
  }

  check fail "empty artifact directory"
  echo 'built' > "${tmp}/art/admin_console.html"
  check fail "artifact without srchash"
  echo 'ffff' > "${tmp}/art/admin_console.html.srchash"
  check fail "artifact built from other sources"
  : > "${tmp}/art/admin_console.html"
  echo "${hash}" > "${tmp}/art/admin_console.html.srchash"
  check fail "empty bundle"
  echo 'built' > "${tmp}/art/admin_console.html"
  check pass "matching artifact"
  if [ "$(cat "${tmp}/tree/pagespeed/system/console/admin_console.html")" = built ] &&
     [ "$(cat "${tmp}/tree/pagespeed/system/console/admin_console.html.srchash")" = "${hash}" ]; then
    echo "ok: bundle and srchash replaced"
  else
    echo "FAIL: bundle and srchash replaced"
    fails=$((fails + 1))
  fi

  if [ "${fails}" -ne 0 ]; then
    echo "self-test: ${fails} failure(s)"
    return 1
  fi
  echo "self-test: all passed"
}

if [ "${1:-}" = "--self-test" ]; then
  self_test
  exit
fi
[ $# -ge 1 ] || { echo "usage: $0 <artifact dir> [tree root]" >&2; exit 2; }
apply "$1" "${2:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
