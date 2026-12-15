#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# policy_rule_vectors.sh -- runs pagespeed-doctor's DaemonHtmlCachePolicy
# resolver against the vectors the module's matcher is tested with
# (test/system/daemon_html/policy_rule_vectors.json, also read by
# test/pagespeed/system/daemon_html_path_rules_test.cc), so the two cannot
# drift. Each case's rule index and off reason must match; a set may also give
# the virtual host's scope and grace ("vhost") and a case the resolved
# "scope", "grace" (seconds), "ignored" (a ; or \ path: the rule's
# default-max-age, grace and scope do not apply) and "fill" (the rule's
# default-max-age in force for the path, -1 none). It then checks the
# doctor refuses what the module refuses. Needs jq; no root, no server.
#
#   DOCTOR=path   the doctor to test (default: install/common/pagespeed-doctor)
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DOCTOR="${DOCTOR:-$ROOT/install/common/pagespeed-doctor}"
VECTORS="${VECTORS:-$ROOT/test/system/daemon_html/policy_rule_vectors.json}"
command -v jq >/dev/null || { echo "FAIL: jq is required"; exit 1; }

W=$(mktemp -d "${TMPDIR:-/tmp}/doctor-vectors.XXXXXX")
trap 'rm -rf "$W"' EXIT
fail=0
cases=0

# resolve RULES_FILE SCOPE GRACE < paths -> one result line per path
resolve() {
  PAGESPEED_DOCTOR_POLICY_TEST="$1" PAGESPEED_DOCTOR_POLICY_TEST_SCOPE="$2" \
    PAGESPEED_DOCTOR_POLICY_TEST_GRACE="$3" sh "$DOCTOR"
}

nsets=$(jq '.sets | length' "$VECTORS")
for ((s = 0; s < nsets; s++)); do
  jq -r ".sets[$s].rules[] | \"\(.[0]) \(.[1])\"" "$VECTORS" > "$W/rules"
  scope=$(jq -r ".sets[$s].vhost.scope // \"agents\"" "$VECTORS")
  grace=$(jq -r ".sets[$s].vhost.grace // \"auto\"" "$VECTORS")
  jq -r ".sets[$s].cases[].path" "$VECTORS" > "$W/paths"
  # expected: rule, off, then scope, grace, ignored, fill or "" when not
  # given; "|"-separated, as a run of tabs would read as one separator
  # and shift the empty fields
  jq -r ".sets[$s].cases[] | [(.rule | tostring), (.off // \"-\"), (.scope // \"\"), ((.grace // \"\") | tostring), (if .ignored == null then \"\" else (.ignored | tostring) end), ((.fill // \"\") | tostring)] | join(\"|\")" \
    "$VECTORS" > "$W/expected"
  if ! resolve "$W/rules" "$scope" "$grace" < "$W/paths" > "$W/got"; then
    echo "FAIL: set $s: the doctor refused a rule: $(cat "$W/got")"; fail=1; continue
  fi
  n=0
  while IFS= read -r path <&3 && IFS='|' read -r e_rule e_off e_scope e_grace e_ign e_fill <&4 &&
        IFS=$'\t' read -r g_rule g_off g_ign g_scope g_grace _g_auto g_fill <&5; do
    n=$((n + 1)); cases=$((cases + 1))
    what="set $s, $path"
    ok=1
    [ "$g_rule" = "$e_rule" ] || { echo "FAIL: $what: rule $g_rule, want $e_rule"; ok=0; }
    [ "$g_off" = "$e_off" ] || { echo "FAIL: $what: off $g_off, want $e_off"; ok=0; }
    if [ -n "$e_scope" ] && [ "$g_scope" != "$e_scope" ]; then echo "FAIL: $what: scope $g_scope, want $e_scope"; ok=0; fi
    if [ -n "$e_grace" ] && [ "$g_grace" != "$e_grace" ]; then echo "FAIL: $what: grace $g_grace, want $e_grace"; ok=0; fi
    if [ -n "$e_ign" ]; then
      want_ign=0; [ "$e_ign" = true ] && want_ign=1
      [ "$g_ign" = "$want_ign" ] || { echo "FAIL: $what: ignored $g_ign, want $want_ign"; ok=0; }
    fi
    if [ -n "$e_fill" ] && [ "$g_fill" != "$e_fill" ]; then echo "FAIL: $what: fill $g_fill, want $e_fill"; ok=0; fi
    [ "$ok" = 1 ] || fail=1
  done 3< "$W/paths" 4< "$W/expected" 5< "$W/got"
  want=$(wc -l < "$W/paths" | tr -d ' ')
  [ "$n" = "$want" ] || { echo "FAIL: set $s: $n results for $want paths"; fail=1; }
done
echo "checked $cases cases in $nsets sets"
[ "$cases" -gt 20 ] || { echo "FAIL: too few cases"; fail=1; }

# Lines the module refuses (pagespeed/system/daemon_html_path_rules.cc): the
# doctor must refuse them too, with the same reason.
refused() { # PATTERN KEYS REASON_SUBSTRING
  printf '%s %s\n' "$1" "$2" > "$W/rules"
  got=$(resolve "$W/rules" agents auto < /dev/null)
  case "$got" in
    refused*"$3"*) echo "PASS: refused: $1 $2" ;;
    *) echo "FAIL: $1 $2: got '$got', want a refusal with '$3'"; fail=1 ;;
  esac
}
accepted() { # PATTERN KEYS
  printf '%s %s\n' "$1" "$2" > "$W/rules"
  if got=$(echo / | resolve "$W/rules" agents auto) && [ "${got%%$'\t'*}" != refused ]; then
    echo "PASS: accepted: $1 $2"
  else
    echo "FAIL: $1 $2 refused: $got"; fail=1
  fi
}
refused 'cart*' off 'must start with /'
refused '*cart' off 'must start with /'
refused '/a?b' off 'holds ?'
refused '/a%2f' off 'holds %'
refused '/a#b' off 'holds #'
refused "/caf$(printf '\303\251')" off 'not ASCII'
refused '/a*b*c*d*e*f*g*h*i*' off 'more than 8 *'
refused "/$(printf 'a%.0s' $(seq 1 512))" off 'longer than 512'
refused /a bogus 'unknown key bogus'
refused /a max-age=600 'use default-max-age=N'
refused /a default-max-age 'default-max-age takes a whole number of seconds'
refused /a default-max-age=86401 'from 0 to 86400'
refused /a default-max-age=-1 'from 0 to 86400'
refused /a default-max-age=1e3 'from 0 to 86400'
refused /a default-max-age=60,Default-Max-Age=60 'given twice'
refused /a off,default-max-age=60 'off takes no other key'
refused /a stale-if-error=60 'not available in this release'
refused /a override-origin 'not available in this release'
refused /a off,grace=60 'off takes no other key'
refused /a off=1 'off takes no value'
refused /a grace=60,grace=60 'given twice'
refused /a grace=60,Grace=30 'given twice'
refused /a grace=86401 'from 0 to 86400'
refused /a grace=-1 'from 0 to 86400'
refused /a grace= 'from 0 to 86400'
refused /a grace=1234567 'from 0 to 86400'
refused /a scope=bots 'agents or all'
refused /a scope 'agents or all'
refused /a grace=60, 'empty key'
refused /a ,off 'empty key'
accepted '*' off
accepted /a/* OFF
accepted /a/* grace=0,scope=all
accepted /a/* Scope=Agents,GRACE=86400
accepted '/a*b*c*d*e*f*g*h*' off
accepted /a/* default-max-age=0
accepted /a/* scope=all,grace=86400,default-max-age=600

[ "$fail" = 0 ] && echo "ALL PASS (policy rule vectors)" || echo "SOME FAILED (policy rule vectors)"
exit "$fail"
