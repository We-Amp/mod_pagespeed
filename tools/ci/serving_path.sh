#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Serving-path classifier of the system-test lanes (docs/ci/pipelines.md,
# "Serving-path filter").
#
# Usage: serving_path.sh BASE [HEAD]   (HEAD defaults to HEAD)
#
# Stdout: `serving=<bool>`, then for every lane `<lane>=<bool>` (the lane
# the rule says is needed) and `today_<lane>=<bool>` (what the positive-list
# path filter of pipeline-pr.yml decides today). One `serving path:` line goes
# to stderr. The exit code is always 0.
#
# The rule is fail-closed. NOT_SERVING_* below are allowlists of paths that
# no system-test lane reads; a path nobody listed is serving. A lane is
# needed when today's positive list matches OR NOT every changed path is
# on that lane's allowlist. A missing or unknown BASE or HEAD, a failed diff
# and an empty diff all print true. `tools/ci/` is serving except the
# release and sweep scripts named in NOT_SERVING_COMMON, so a new script is
# serving until someone lists it. The test script checks the list against the
# `tools/ci/` files the lanes call, comment lines excepted.
#
# This is a SHADOW classifier: pr_tier_scope.sh logs what it would change and
# nothing reads its output yet. Like docs_only.sh it is read from the default
# branch, never from the tree under test.
#
# The lines that differ between the product repositories are the three
# sections marked REPO-SPECIFIC.

# shellcheck disable=SC2034  # the per-lane variables are read indirectly
set -uo pipefail

# --- REPO-SPECIFIC: the lanes ---------------------------------------------------
LANES=(nginx_sys apache_sys)
# How the `Diff against the base commit` step of pipeline-pr.yml lists paths.
TODAY_DIFF_OPT='-M'

# Paths no lane reads, in either port's lanes.
NOT_SERVING_COMMON='docs/|changelog\.d/|html/|\.oss-scanner/|\.github/|\.vscode/|\.githooks/|[^/]+\.md$|THIRD-PARTY-NOTICES$|NOTICE$|LICENSE$|\.clang-format$|\.clang-tidy$|\.rat-excludes$|\.pre-commit-config\.yaml$|\.gitignore$|\.git-blame-ignore-revs$|[^/]+\.bat$|sbom/|packaging/|aspnetcore/|benchmark/|test/(net|browser|doctor|load|package-test|tools)/|test/main\.cc$|test/test_runner\.h$|test/pagespeed/(kernel|automatic|opt|system|tools|envoy)/|test/system/(envoy|cpanel|el9-selinux)/|pagespeed/envoy/|tools/(html-parse-corpus|js-minify-corpus|pack-loader-corpus|rule-pack-filter-corpus|url-corpus|dependency|sbom|changelog|console-audit|stress)/|install/(iis|debian|rpm|centos|ubuntu|upgrade_test)/'
# tools/ci/ is serving by default; only these release and sweep scripts, their
# test_ twins and the test data are not.
TOOLS_CI_EXCEPT='release_[^/]*|ref_guard\.sh|nightly_red_report\.sh|runner_health\.sh|sweep-queued-runs\.sh|check-workflow-shape\.sh|check_reusable_permissions\.py|check-public-hygiene\.sh|ci_release_gate\.sh|rehearsal_fulltier_gate\.sh|pair_rehearsal\.sh|infra_classify\.sh|test_(release_|ref_guard|nightly_red_report|runner_health|sweep_queued_runs|check_workflow_shape|check_reusable_permissions|check_public_hygiene|ci_release_gate|rehearsal_fulltier_gate|pair_rehearsal|nginx_org_lane|infra_classify)[^/]*\.sh|testdata/'
NOT_SERVING_COMMON="${NOT_SERVING_COMMON}|tools/ci/(${TOOLS_CI_EXCEPT})"

# Extra paths one lane does not read (the other port, IIS).
NOT_SERVING_nginx_sys='pagespeed/(apache|iis|windows)/|test/pagespeed/(apache|iis)/|test/iis/|test/system/iis/|test/system/run_system_tests\.sh|test/system/setup_apache_test\.sh|test/system/external_origin/|install/debug\.conf\.template'
NOT_SERVING_apache_sys='pagespeed/(nginx|iis|windows)/|test/pagespeed/(nginx|iis)/|test/iis/|test/system/(nginx|iis|nginx_lane_filter)/|test/system/run_nginx_tests\.sh|test/system/nginx_secondary_vhosts\.conf\.in'

# --- REPO-SPECIFIC: today's positive lists ---------------------------------------
# Verbatim copies of the `Diff against the base commit` step of
# pipeline-pr.yml; test_serving_path.sh fails when the workflow drifts.
OLD_SERVING='net/instaweb/rewriter/(public/)?(domain_lawyer|domain_rewrite_filter|url_namer|measurement_proxy_url_namer|resource_fetch|resource_namer|rewrite_options|rewrite_query|server_context|url_input_resource)|net/instaweb/http/(public/)?(cache_url_async_fetcher|http_cache)|pagespeed/kernel/http/(google_url|url_backend|url_spellings|configured_host|domain_registry)|third_party/ada[.-]'
OLD_nginx_sys='pagespeed/nginx/|test/pagespeed/nginx/|test/system/nginx/|test/system/automatic/|test/system/system/|pagespeed/system/|test/system/run_nginx_tests\.sh|test/system/nginx_secondary_vhosts\.conf\.in|test/system/nginx_lane_filter/|test/system/optimizer-test-pin\.json|test/system/optimizer_lane\.sh|test/system/pagespeed_test_framework/|test/system/daemon_html/|test/system/conftest\.py|test/system/pytest\.ini|test/system/requirements\.txt|install/mod_pagespeed_test/|install/mod_pagespeed_example/|install/do_not_modify/|test/system/part_times\.txt|tools/ci/(collect-systest-diagnostics|systest_parts)\.sh'
OLD_apache_sys='pagespeed/apache/|test/pagespeed/apache/|test/system/automatic/|test/system/system/|pagespeed/system/|test/system/run_system_tests\.sh|test/system/setup_apache_test\.sh|test/system/external_origin/|test/system/optimizer-test-pin\.json|test/system/optimizer_lane\.sh|test/system/pagespeed_test_framework/|test/system/daemon_html/|test/system/conftest\.py|test/system/pytest\.ini|test/system/requirements\.txt|install/mod_pagespeed_test/|install/mod_pagespeed_example/|install/do_not_modify/|install/debug\.conf\.template|test/system/part_times\.txt|tools/ci/(collect-systest-diagnostics|systest_parts)\.sh'
# --- end of the repo-specific sections -------------------------------------------

# The regex today's filter builds for a lane.
old_regex() {
  local v="OLD_$1"
  if [ -n "${OLD_SERVING}" ]; then
    printf '^(%s|%s)' "${OLD_SERVING}" "${!v}"
  else
    printf '^(%s)' "${!v}"
  fi
}

# all_true <reason>: every output true.
all_true() {
  local l
  echo "serving=true"
  for l in "${LANES[@]}"; do echo "${l}=true"; echo "today_${l}=true"; done
  echo "serving path: serving=true lanes=all-true ($1)" >&2
  exit 0
}

# off_list <regex> <list>: true when some path is off the allowlist.
off_list() {
  # A here-string, not a pipe: under pipefail a writer killed by SIGPIPE would
  # turn the result around.
  [ -n "$(grep -vE "^(${1})" <<< "$2" | head -n 1)" ]
}

# any_match <regex> <list>: true when some path matches the regex.
any_match() {
  grep -qE "$1" <<< "$2"
}

base="${1:-}"
head="${2:-HEAD}"
[ -n "${base}" ] || all_true "no base commit"
git rev-parse -q --verify "${base}^{commit}" >/dev/null 2>&1 || all_true "base ${base} unknown"
git rev-parse -q --verify "${head}^{commit}" >/dev/null 2>&1 || all_true "head ${head} unknown"
# New rule: renames are not detected, so a move out of a serving path still
# lists the path it left. Today's filter reads its own list (TODAY_DIFF_OPT).
changed="$(git diff --no-renames --name-only "${base}...${head}" 2>/dev/null)" || all_true "diff failed"
[ -n "${changed}" ] || all_true "empty diff"
today_list="$(git diff "${TODAY_DIFF_OPT}" --name-only "${base}...${head}" 2>/dev/null)" || all_true "diff failed"
n="$(printf '%s\n' "${changed}" | wc -l | tr -d ' ')"

serving=false
off_list "${NOT_SERVING_COMMON}" "${changed}" && serving=true
first_serving="$(grep -vE "^(${NOT_SERVING_COMMON})" <<< "${changed}" | head -n 1)"

out="serving=${serving}"
line="serving path: serving=${serving}"
for l in "${LANES[@]}"; do
  v="NOT_SERVING_${l}"
  need=false
  off_list "${NOT_SERVING_COMMON}|${!v}" "${changed}" && need=true
  today=false
  any_match "$(old_regex "${l}")" "${today_list}" && today=true
  # The rule widens today's filter; it never narrows it. A path today's list
  # matches is read by the lane, so a lane the old filter runs still runs.
  new=false
  if [ "${need}" = true ] || [ "${today}" = true ]; then new=true; fi
  out="${out}"$'\n'"${l}=${new}"$'\n'"today_${l}=${today}"
  line="${line} ${l}: would_run=${new} today_runs=${today}"
  [ "${new}" = "${today}" ] || line="${line}(differs)"
done
line="${line} paths=${n}"
[ -z "${first_serving}" ] || line="${line} first_serving=${first_serving}"
printf '%s\n' "${out}"
echo "${line}" >&2
