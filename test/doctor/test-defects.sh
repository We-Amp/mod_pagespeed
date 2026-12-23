#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# test-defects.sh -- regression tests for pagespeed-doctor against stub
# nginx / apache2ctl binaries: no server and no package needed, but it must
# run as root (the config test is skipped otherwise) in a THROWAWAY
# environment such as a container: it creates /etc/apache2 if missing and
# runs the doctor on files it plants. Used by run-container-test.sh's
# image, or directly:
#
#   docker run --rm -v "$PWD:/src:ro" ubuntu:24.04 bash -c \
#     'apt-get update -qq && apt-get install -y -qq jq curl >/dev/null && bash /src/test/doctor/test-defects.sh'
#
#   DOCTOR=path   the doctor to test (default: install/common/pagespeed-doctor)
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
DOCTOR="${DOCTOR:-$ROOT/install/common/pagespeed-doctor}"
[ "$(id -u)" = 0 ] || { echo "FAIL: run as root, in a throwaway container"; exit 1; }
command -v jq >/dev/null || { echo "FAIL: jq is required"; exit 1; }

W=$(mktemp -d /tmp/doctor-defects.XXXXXX)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/bin" /etc/apache2
export STUB_MARK="$W/mark"
cat > "$W/bin/nginx" <<'STUB'
#!/bin/sh
case "$1" in
  -v) echo "nginx version: nginx/1.24.0" >&2 ;;
  -V) echo "nginx version: nginx/1.24.0" >&2; echo "configure arguments: --prefix=/tmp --conf-path=/etc/nginx/nginx.conf" >&2 ;;
  *) echo "ran $*" >> "$STUB_MARK" ;;
esac
STUB
cat > "$W/bin/apache2ctl" <<'STUB'
#!/bin/sh
case "$1" in
  -v) echo "Server version: Apache/2.4.58 (Ubuntu)" ;;
  -V) echo 'Server version: Apache/2.4.58'; echo ' -D HTTPD_ROOT="/etc/apache2"'; echo ' -D SERVER_CONFIG_FILE="apache2.conf"' ;;
  *) echo "ran $*" >> "$STUB_MARK" ;;
esac
STUB
chmod +x "$W/bin/nginx" "$W/bin/apache2ctl"
export PATH="$W/bin:$PATH"

fail=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fail=1; fi; }
# run SERVER CONF -> $OUT; the stub's marker file shows whether the config test ran
run() {
  rm -f "$STUB_MARK"
  OUT=$(sh "$DOCTOR" --json --server "$1" --config "$2" 2>/dev/null)
}
# shellcheck disable=SC2329 # called from the eval in check
field() { echo "$OUT" | jq -r --arg id "$1" ".checks[] | select(.id == \$id) | $2"; }

# 1. An Apache include the doctor cannot resolve may hold the LoadModule
# line: the config test must be skipped (fail closed), never run unshielded.
mkdir -p "$W/c1"
# shellcheck disable=SC2016 # a literal ${VARIABLE} for the doctor to read
printf 'Include ${PSD_DEFINITELY_UNSET}/mods/*.load\nModPagespeedFileCachePath %s/c1\n' "$W" > "$W/c1/a.conf"
run apache "$W/c1/a.conf"
check "unresolved include: the config test did not run" "[ ! -e '$STUB_MARK' ]"
check "unresolved include: D03 skipped configtest_not_isolated" \
  "[ \"\$(field D03 '\"\\(.status) \\(.code)\"')\" = 'skip configtest_not_isolated' ]"

# 2. A relative cache path is never handed to find: "-delete" would be an
# expression run against the working directory.
mkdir -p "$W/c2/-delete"; chmod 777 "$W/c2/-delete" "$W"; : > "$W/c2/victim"
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\npagespeed FileCachePath -delete;\n' > "$W/c2.conf"
( cd "$W/c2" && sh "$DOCTOR" --json --server nginx --config "$W/c2.conf" > "$W/c2.out" 2>/dev/null )
OUT=$(cat "$W/c2.out")
check "relative cache path: the working directory is untouched" "[ -e '$W/c2/victim' ]"
check "relative cache path: D11 reports cache_path_relative" \
  "[ \"\$(field D11 '.code')\" = cache_path_relative ]"

# 3. A glob in a cache path is a literal name, not its sibling directories.
mkdir -p "$W/c3/cache1" "$W/c3/cache2"
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\npagespeed FileCachePath "%s/c3/cache*";\n' "$W" > "$W/c3.conf"
run nginx "$W/c3.conf"
check "glob cache path: D11 names one path" "[ \"\$(field D11 '.evidence | length')\" = 1 ]"
check "glob cache path: no sibling directory in the output" "! echo \"\$OUT\" | grep -q 'cache1'"

# 4. A directive split across lines is parsed (nginx: statement to its ';';
# Apache: backslash continuation). The cache directory does not exist, so the
# skip reason names it.
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\npagespeed\n  FileCachePath\n    %s/c4/ngx-cache;\n' "$W" > "$W/c4.conf"
run nginx "$W/c4.conf"
check "nginx split directive: the cache path is found" \
  "field D03 '.reason' | grep -q '$W/c4/ngx-cache'"
printf 'LoadModule pagespeed_module /x/mod_pagespeed.so\nModPagespeedFileCachePath \\\n    %s/c4/apache-cache\n' "$W" > "$W/c4a.conf"
run apache "$W/c4a.conf"
check "apache continuation: the cache path is found" \
  "field D03 '.reason' | grep -q '$W/c4/apache-cache'"

# 5. A ' #' inside quotes is not a comment: the statement keeps its ';' and
# the next directive is not glued onto it.
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\nreturn 200 "a #b";\npagespeed FileCachePath %s/c5/cacheC;\n' "$W" > "$W/c5.conf"
run nginx "$W/c5.conf"
check "nginx quoted ' #': the cache path after it is found" \
  "field D03 '.reason' | grep -q '$W/c5/cacheC'"

# 6. A comment line ends an Apache continuation: the directive after it is
# its own.
printf 'LoadModule pagespeed_module /x/mod_pagespeed.so\nModPagespeedEnableFilters \\\n# a comment\nModPagespeedFileCachePath %s/c6/cache\n' "$W" > "$W/c6.conf"
run apache "$W/c6.conf"
check "apache continuation then comment line: the cache path is found" \
  "field D03 '.reason' | grep -q '$W/c6/cache'"

# 7. nginx starts a comment at a word start, also right after ';' (no space),
# and a quote only at a word start: an apostrophe inside a word is plain.
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\ngzip on;#note\npagespeed FileCachePath %s/c7/cacheA;\n' "$W" > "$W/c7a.conf"
run nginx "$W/c7a.conf"
check "nginx ';#note' without a space: the cache path after it is found" \
  "field D03 '.reason' | grep -q '$W/c7/cacheA'"
printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\nadd_header X-Note it'"'"'s;\npagespeed FileCachePath %s/c7/cacheB;\n' "$W" > "$W/c7b.conf"
run nginx "$W/c7b.conf"
check "nginx apostrophe inside a word: the cache path after it is found" \
  "field D03 '.reason' | grep -q '$W/c7/cacheB'"

# 8. The agent-serving chain (D13-D18). A planted nginx configuration, a
# pagespeed-shared.conf in the parent directory of DaemonVolumePath, a statistics stub
# (PAGESPEED_DOCTOR_STATS_FILE) and a fake /proc (PAGESPEED_DOCTOR_PROC_ROOT).
A="$W/agent"
mkdir -p "$A/vol/cache" "$A/logs" "$A/proc/self"
chmod -R 777 "$A"
# shellcheck disable=SC2329 # called from the eval in check
gap_fix() { sed -n "s/^# $1|[a-z]*|[^|]*|//p" "$DOCTOR"; }
# agent_conf [EXTRA...]: a config with the module loaded and the volume set
agent_conf() {
  { printf 'load_module modules/ngx_pagespeed_module.so;\npagespeed on;\npagespeed DaemonVolumePath %s/vol/cache;\n' "$A"
    for _l in "$@"; do printf 'pagespeed %s;\n' "$_l"; done; } > "$A/agent.conf"
}
agent_shared() { printf '%s\n' "$@" > "$A/vol/pagespeed-shared.conf"; }
# agent_stats MINOR [AGE_MISSING [AGE_BELOW15]]: the gap statistics hold the
# time a gap was last seen; an age is seconds before the page's timestamp.
agent_stats() {
  _now=1800000000
  _g() { if [ -n "$1" ]; then echo $(( _now - $1 )); else echo 0; fi; }
  printf '{"variables": {"daemon_optimizer_api_minor": %s,"daemon_html_serve_gap_library_missing": %s,"daemon_html_serve_gap_library_below_1_15": %s}, "timestamp_ms": %s000}\n' \
    "$1" "$(_g "${2:-}")" "$(_g "${3:-}")" "$_now" > "$A/stats.json"
}
run_agent() { # runs against $A/agent.conf with the stubs
  rm -f "$STUB_MARK"
  OUT=$(PAGESPEED_DOCTOR_STATS_FILE="$A/stats.json" PAGESPEED_DOCTOR_PROC_ROOT="$A/proc" \
    sh "$DOCTOR" --json --server nginx --config "$A/agent.conf" 2>/dev/null)
}
good_shared=(pid=4242 agent_optimize_entitled=true html_mode=full derives_module_markdown=true)

# 8a. Not configured: all six skipped with one code, the verdict unaffected.
agent_conf; agent_stats 17; agent_shared "${good_shared[@]}"
run_agent
check "agent: not configured: D13-D18 all skip agent_serving_not_configured" \
  "[ \"\$(echo \"\$OUT\" | jq -r '[.checks[] | select(.id | test(\"^D1[3-8]\$\")) | select(.status == \"skip\" and .code == \"agent_serving_not_configured\")] | length')\" = 6 ]"

# 8b. AgentOptimize on, no serve mode: D16 passes with the info line; the
# serving links are skipped.
agent_conf "AgentOptimize on"
run_agent
check "agent: report-only: D16 passes" "[ \"\$(field D16 '.status')\" = pass ]"
check "agent: report-only: D13 skipped serve_mode_off" "[ \"\$(field D13 '.code')\" = serve_mode_off ]"

check "agent: report-only: checks come out in order D13..D18" \
  "[ \"\$(echo \"\$OUT\" | jq -r '[.checks[] | select(.id | test(\"^D1[3-8]\$\")) | .id] | join(\",\")')\" = D13,D14,D15,D16,D17,D18 ]"

# 8c. The whole chain in order.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs"
run_agent
check "agent: complete chain: D13-D17 pass" \
  "[ \"\$(echo \"\$OUT\" | jq -r '[.checks[] | select(.id | test(\"^D1[3-7]\$\")) | .status] | join(\",\")')\" = pass,pass,pass,pass,pass ]"
check "agent: complete chain: D18 passes with an empty process table" "[ \"\$(field D18 '.status')\" = pass ]"

# 8d. Each link, alone.
agent_conf "DaemonHtmlCache serve-variants" "LogDir $A/logs"
run_agent
check "agent: no AgentOptimize: D16 fails module_agent_optimize_off" "[ \"\$(field D16 '.code')\" = module_agent_optimize_off ]"
check "agent: no AgentOptimize: the fix is the table's" "[ \"\$(field D16 '.fix.hint')\" = \"\$(gap_fix module_agent_optimize_off)\" ]"
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs"
agent_stats 14; run_agent
check "agent: C API 1.14: D13 fails library_below_1_15" "[ \"\$(field D13 '.code')\" = library_below_1_15 ]"
check "agent: C API 1.14: the fix is the table's" "[ \"\$(field D13 '.fix.hint')\" = \"\$(gap_fix library_below_1_15)\" ]"
agent_stats 0; run_agent
check "agent: no library: D13 fails library_missing" "[ \"\$(field D13 '.code')\" = library_missing ]"
# A grace window under serve-cached-html needs C API 1.18: D13 passes and says so.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-cached-html" "DaemonHtmlCacheGrace 600" "LogDir $A/logs"
agent_stats 17; run_agent
check "agent: grace below C API 1.18: D13 passes and names DaemonHtmlCacheGrace" \
  "[ \"\$(field D13 '.status')\" = pass ] && field D13 '.message' | grep -q 'DaemonHtmlCacheGrace 600 needs C API 1.18'"
agent_stats 18; run_agent
check "agent: grace with C API 1.18: D13 passes without the note" \
  "[ \"\$(field D13 '.status')\" = pass ] && ! field D13 '.message' | grep -q DaemonHtmlCacheGrace"
# Auto grace (unset, or a value that is not a number) is 3600 s under the
# agents scope, the default, and 0 under all.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-cached-html" "DaemonHtmlCacheServeScope agents" "DaemonHtmlCacheGrace auto" "LogDir $A/logs"
agent_stats 17; run_agent
check "agent: auto grace, scope agents, C API 1.17: D13 passes with the note" \
  "[ \"\$(field D13 '.status')\" = pass ] && field D13 '.message' | grep -q 'auto: 3600 s under DaemonHtmlCacheServeScope agents) needs C API 1.18'"
agent_stats 18; run_agent
check "agent: auto grace, scope agents, C API 1.18: no note" \
  "[ \"\$(field D13 '.status')\" = pass ] && ! field D13 '.message' | grep -q DaemonHtmlCacheGrace"
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-cached-html" "LogDir $A/logs"
agent_stats 17; run_agent
check "agent: grace unset, scope agents by default, C API 1.17: D13 passes with the note" \
  "[ \"\$(field D13 '.status')\" = pass ] && field D13 '.message' | grep -q 'auto: 3600 s under DaemonHtmlCacheServeScope agents) needs C API 1.18'"
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-cached-html" "DaemonHtmlCacheServeScope all" "DaemonHtmlCacheGrace auto" "LogDir $A/logs"
run_agent
check "agent: auto grace, scope all, C API 1.17: no note" \
  "[ \"\$(field D13 '.status')\" = pass ] && ! field D13 '.message' | grep -q DaemonHtmlCacheGrace"
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs"
agent_stats 17
rm -f "$A/stats.json"; run_agent
check "agent: no statistics, no package: D13 warns library_unknown" "[ \"\$(field D13 '.code')\" = library_unknown ]"
agent_stats 17

rm -f "$A/vol/pagespeed-shared.conf"; run_agent
check "agent: no shared config: D14 fails worker_config_missing" "[ \"\$(field D14 '.code')\" = worker_config_missing ]"
check "agent: no shared config: D14 fix is the table's" "[ \"\$(field D14 '.fix.hint')\" = \"\$(gap_fix worker_config_missing)\" ]"
check "agent: no shared config: D15 skipped" "[ \"\$(field D15 '.status')\" = skip ]"
agent_shared pid=4242 agent_optimize_entitled=false html_mode=full derives_module_markdown=true; run_agent
check "agent: worker without agent optimization: D14 fails worker_agent_optimize_off" "[ \"\$(field D14 '.code')\" = worker_agent_optimize_off ]"
agent_shared pid=4242 agent_optimize_entitled=true html_mode=off derives_module_markdown=false; run_agent
check "agent: worker does not derive copies: D15 fails worker_html_mode" "[ \"\$(field D15 '.code')\" = worker_html_mode ]"
agent_shared pid=4242 agent_optimize_entitled=true html_mode=markdown-static; run_agent
check "agent: older worker, markdown-static: D15 passes" "[ \"\$(field D15 '.status')\" = pass ]"
agent_shared pid=4242 agent_optimize_entitled=true; run_agent
check "agent: older worker, no html_mode (full): D15 fails" "[ \"\$(field D15 '.code')\" = worker_html_mode ]"
agent_shared "${good_shared[@]}"

agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants"; run_agent
check "agent: no LogDir: D17 warns logdir_unset" "[ \"\$(field D17 '.code')\" = logdir_unset ] && [ \"\$(field D17 '.status')\" = warn ]"
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/missing"; run_agent
check "agent: LogDir does not exist: D17 warns logdir_not_writable" "[ \"\$(field D17 '.code')\" = logdir_not_writable ]"

# 8d2. AgentOptimize in one virtual host, the serve mode in another: the
# configuration has both, the module's gap statistic says otherwise.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs"
printf '%s\n' '{"variables": {"daemon_optimizer_api_minor": 17,"daemon_html_serve_gap_module_agent_optimize_off": 1799999990}, "timestamp_ms": 1800000000000}' > "$A/stats.json"; run_agent
check "agent: split virtual hosts: D16 fails module_agent_optimize_off" "[ \"\$(field D16 '.code')\" = module_agent_optimize_off ]"
printf '%s\n' '{"variables": {"daemon_optimizer_api_minor": 17,"daemon_html_serve_gap_module_agent_optimize_off": 1799990000}, "timestamp_ms": 1800000000000}' > "$A/stats.json"; run_agent
check "agent: split virtual hosts: a stale gap statistic leaves D16 passing" "[ \"\$(field D16 '.status')\" = pass ]"
agent_stats 17

# 8e. D18, from a fake /proc: a deleted executable, a deleted library, a
# worker newer than the web server while the library gap is set.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs"
P="$A/proc"
mkdir -p "$P/100" "$P/4242"
echo nginx > "$P/100/comm"
echo 'pagespeed-worker' > "$P/4242/comm"
printf '100 (nginx) S 1 100 100 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 5000 0 0\n' > "$P/100/stat"
printf '4242 (pagespeed-worker) S 1 4242 4242 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 9000 0 0\n' > "$P/4242/stat"
: > "$P/100/maps"
run_agent
check "agent: D18 passes with nothing replaced" "[ \"\$(field D18 '.status')\" = pass ]"
ln -s "/usr/bin/pagespeed-worker (deleted)" "$P/4242/exe"; run_agent
check "agent: D18 warns restart_order for a deleted worker executable" "[ \"\$(field D18 '.code')\" = restart_order ] && [ \"\$(field D18 '.status')\" = warn ]"
check "agent: D18 fix is the table's" "[ \"\$(field D18 '.fix.hint')\" = \"\$(gap_fix restart_order)\" ]"
rm -f "$P/4242/exe"
echo '7f00-7f01 r-xp 0 08:01 9 /usr/lib/libpagespeed.so (deleted)' > "$P/100/maps"; run_agent
check "agent: D18 warns for a deleted library mapped in the web server" "[ \"\$(field D18 '.code')\" = restart_order ]"
echo '7f00-7f01 r-xp 0 08:01 9 /usr/lib/nginx/modules/ngx_pagespeed_module.so (deleted)' > "$P/100/maps"; run_agent
check "agent: D18 ignores a replaced module .so" "[ \"\$(field D18 '.status')\" = pass ]"
: > "$P/100/maps"
agent_stats 0 30; run_agent
check "agent: D18 warns when the worker is newer and the library gap is set" "[ \"\$(field D18 '.code')\" = restart_order ]"
# A pid that is not an optimizer (reused, or a container's pid 1) is not trusted.
echo systemd > "$P/4242/comm"; ln -s "/usr/bin/pagespeed-worker (deleted)" "$P/4242/exe"; run_agent
check "agent: D18 ignores a pid whose process is not an optimizer" "[ \"\$(field D18 '.status')\" = pass ]"
rm -f "$P/4242/exe"; echo pagespeed-worker > "$P/4242/comm"
agent_stats 0 3600; run_agent
check "agent: D18 ignores a stale library gap (last seen an hour ago)" "[ \"\$(field D18 '.status')\" = pass ]"
agent_stats 17; run_agent
check "agent: D18 ignores a newer worker when no library gap is set" "[ \"\$(field D18 '.status')\" = pass ]"
check "agent: no failure from the chain leaves other checks alone" "[ \"\$(field D12 '.id')\" = D12 ]"

# 9. DaemonHtmlCachePolicy rules (D16 and --html-cache-path). Every pattern
# starts with /pz-, so the output can be checked for patterns: none may
# appear (a rule is named by position, id, file:line and keys).
: > "$P/100/maps"; rm -f "$P/4242/exe"
# shellcheck disable=SC2329 # called from the eval in check
pol() { echo "$OUT" | jq -r '[.checks[] | select(.id == "D16") | .evidence[] | select(.policy != null) | "\(.severity):\(.policy)"] | join(" ")'; }
# shellcheck disable=SC2329 # called from the eval in check
pol_msg() { echo "$OUT" | jq -r --arg p "$1" '.checks[] | select(.id == "D16") | .evidence[] | select(.policy == $p) | .message'; }
no_pattern() { check "$1: no rule pattern in the output" "! echo \"\$OUT\" | grep -q '/pz-'"; }
run_conf() { # SERVER CONF [ARGS...] -> $OUT
  _srv=$1; _cf=$2; shift 2
  rm -f "$STUB_MARK"
  OUT=$(PAGESPEED_DOCTOR_STATS_FILE="$A/stats.json" PAGESPEED_DOCTOR_PROC_ROOT="$A/proc" \
    sh "$DOCTOR" --json --server "$_srv" --config "$_cf" "$@" 2>/dev/null)
}
serve_html=("AgentOptimize on" "DaemonHtmlCache serve-cached-html" "LogDir $A/logs")

# 9a. Lines the module refuses fail D16 with the serving-gap code; max-age
# names default-max-age; default-max-age past 86400 names the range.
agent_conf "${serve_html[@]}" "DaemonHtmlCachePolicy /pz-a bogus" "DaemonHtmlCachePolicy /pz-b max-age=600" \
  "DaemonHtmlCachePolicy /pz-c default-max-age=86401" "DaemonHtmlCachePolicy /pz-d off,grace=60" \
  "DaemonHtmlCachePolicy /pz-e?x off" "DaemonHtmlCachePolicy /pz-f grace=60 scope=all"
agent_stats 18; run_agent
check "policy: refused lines: D16 fails policy_rule_refused" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'fail policy_rule_refused' ]"
check "policy: refused lines: six refusals" "[ \"\$(pol)\" = 'fail:policy_rule_refused fail:policy_rule_refused fail:policy_rule_refused fail:policy_rule_refused fail:policy_rule_refused fail:policy_rule_refused' ]"
check "policy: refused lines: the fix is the table's" "field D16 '.fix.hint' | grep -qF \"\$(gap_fix policy_rule_refused)\""
check "policy: max-age is refused, naming default-max-age" "pol_msg policy_rule_refused | grep -q 'unknown key max-age; use default-max-age=N'"
check "policy: default-max-age past 86400: refused, naming the range" \
  "pol_msg policy_rule_refused | grep -q 'the key default-max-age takes a whole number of seconds from 0 to 86400'"
check "policy: refused lines are named by file:line" "pol_msg policy_rule_refused | grep -q 'agent.conf:7 is refused'"
check "policy: keys with a space are refused with the comma form" "pol_msg policy_rule_refused | grep -q 'separate keys with commas'"
no_pattern "policy: refused lines"

# 9b. Unreachable rules (duplicate, shadowed by an earlier X*) and an X*
# without a slash.
agent_conf "${serve_html[@]}" "DaemonHtmlCachePolicy /pz-shop/* off" "DaemonHtmlCachePolicy /pz-shop/x grace=60" \
  "DaemonHtmlCachePolicy /pz-shop/* off" "DaemonHtmlCachePolicy /pz-cart* off"
run_agent
check "policy: unreachable: D16 warns policy_rule_unreachable" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_rule_unreachable' ]"
check "policy: unreachable: two rules, then the X* note" \
  "[ \"\$(pol)\" = 'warn:policy_rule_unreachable warn:policy_rule_unreachable info:policy_prefix_without_slash' ]"
check "policy: unreachable: named by position and keys" "pol_msg policy_rule_unreachable | grep -q '^rule 1:[0-9a-f]\\{8\\} \\[grace=60\\] at .*agent.conf:8 can never match: rule 0:'"
check "policy: unreachable: the duplicate" "pol_msg policy_rule_unreachable | grep -q '^rule 2:.* has the same pattern and comes first'"
check "policy: X* without a slash: a note naming rule 3" "pol_msg policy_prefix_without_slash | grep -q '^rule 3:.* ends in \\* right after a name'"
no_pattern "policy: unreachable"
# shellcheck disable=SC2034 # read by the eval in check
OUT_H=$(PAGESPEED_DOCTOR_STATS_FILE="$A/stats.json" PAGESPEED_DOCTOR_PROC_ROOT="$A/proc" sh "$DOCTOR" --server nginx --config "$A/agent.conf" 2>/dev/null)
check "policy: human output lists each finding under D16" \
  "echo \"\$OUT_H\" | grep -q '^        - warning: rule 1:' && echo \"\$OUT_H\" | grep -q '^        - note: rule 3:'"
check "policy: human output: no rule pattern" "! echo \"\$OUT_H\" | grep -q '/pz-'"

# 9c. A rule that widens scope (scope=all on an agents virtual host); the
# virtual host's grace does not carry over.
agent_conf "${serve_html[@]}" "DaemonHtmlCacheGrace 600" "DaemonHtmlCachePolicy /pz-docs/* scope=all"
run_agent
check "policy: scope=all on an agents vhost: D16 warns policy_scope_widens" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_scope_widens' ]"
check "policy: widening: the vhost's grace does not carry over" "pol_msg policy_scope_widens | grep -q 'DaemonHtmlCacheGrace does not carry over'"
agent_conf "${serve_html[@]}" "DaemonHtmlCacheServeScope all" "DaemonHtmlCachePolicy /pz-docs/* scope=all"
run_agent
check "policy: scope=all on an all vhost: no finding, D16 passes" "[ \"\$(field D16 '.status')\" = pass ] && [ -z \"\$(pol)\" ]"
check "policy: no finding: the message counts the rules" "field D16 '.message' | grep -q 'DaemonHtmlCachePolicy: 1 rule line(s), nothing to note'"

# 9d. grace= needs C API 1.18 under serve-cached-html.
agent_conf "${serve_html[@]}" "DaemonHtmlCachePolicy /pz-blog/* grace=600"
agent_stats 17; run_agent
check "policy: grace with C API 1.17: D16 warns policy_grace_needs_1_18" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_grace_needs_1_18' ]"
check "policy: grace with C API 1.17: names the rule and its keys" "pol_msg policy_grace_needs_1_18 | grep -q '^rule 0:.* \\[grace=600\\] .*C API 1.17'"
agent_stats 18; run_agent
check "policy: grace with C API 1.18: D16 passes" "[ \"\$(field D16 '.status')\" = pass ] && [ -z \"\$(pol)\" ]"

# 9e. grace= has no effect under serve-variants.
agent_conf "AgentOptimize on" "DaemonHtmlCache serve-variants" "LogDir $A/logs" "DaemonHtmlCachePolicy /pz-blog/* grace=600"
run_agent
check "policy: grace under serve-variants: D16 warns policy_grace_no_effect" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_grace_no_effect' ]"

# 9f. Rules where the HTML cache does not serve: report-only (only off
# shapes the report) and off.
agent_conf "AgentOptimize on" "DaemonHtmlCache report-only" "DaemonHtmlCachePolicy /pz-blog/* grace=600"
run_agent
check "policy: grace under report-only: D16 warns policy_rules_no_effect" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_rules_no_effect' ]"
agent_conf "AgentOptimize on" "DaemonHtmlCache report-only" "DaemonHtmlCachePolicy /pz-cart/* off"
run_agent
check "policy: off rules under report-only: a note, D16 passes" "[ \"\$(field D16 '.status')\" = pass ] && [ \"\$(pol)\" = info:policy_rules_no_effect ]"
agent_conf "DaemonHtmlCachePolicy /pz-cart/* off"
run_agent
check "policy: agent serving not configured: D16 still reads the rules" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_rules_no_effect' ]"
check "policy: agent serving not configured: the other links stay skipped" "[ \"\$(field D13 '.code')\" = agent_serving_not_configured ]"

# 9f2. default-max-age: 0 is a note that it does not turn caching off; a
# value past DaemonHtmlCacheMaxAge is capped; with scope=all such pages
# reach every visitor; without it, on an all virtual host, agents only;
# below C API 1.15 nothing is stored with it.
agent_conf "${serve_html[@]}" "DaemonHtmlCacheMaxAge 300" "DaemonHtmlCachePolicy /pz-news/* default-max-age=0" \
  "DaemonHtmlCachePolicy /pz-blog/* default-max-age=600" "DaemonHtmlCachePolicy /pz-docs/* default-max-age=60,scope=all"
agent_stats 18; run_agent
check "policy: default-max-age=0: a note that it does not turn caching off" \
  "pol_msg policy_fill_zero | grep -q '^rule 0:[0-9a-f]\\{8\\} \\[default-max-age=0\\] at .*agent.conf:8 sets default-max-age=0: .*does not turn caching off: use off'"
check "policy: default-max-age past DaemonHtmlCacheMaxAge: capped" \
  "pol_msg policy_fill_capped | grep -q '^rule 1:.* sets default-max-age=600, above DaemonHtmlCacheMaxAge 300: such pages are stored for 300 s'"
check "policy: default-max-age with scope=all: every visitor" \
  "pol_msg policy_fill_to_all | grep -q '^rule 2:.* \\[default-max-age=60,scope=all\\] .*answered to every visitor'"
check "policy: default-max-age findings: D16 warns" "[ \"\$(field D16 '.status')\" = warn ]"
no_pattern "policy: default-max-age"
agent_stats 14; run_agent
check "policy: default-max-age with C API 1.14: needs 1.15" \
  "pol_msg policy_fill_needs_1_15 | grep -q '^rule 1:.* sets default-max-age=600, but the optimizer library has C API 1.14'"
agent_conf "${serve_html[@]}" "DaemonHtmlCacheServeScope all" "DaemonHtmlCachePolicy /pz-blog/* default-max-age=600"
agent_stats 18; run_agent
check "policy: default-max-age on an all vhost: agents only, a note" \
  "[ \"\$(field D16 '.status')\" = pass ] && [ \"\$(pol)\" = info:policy_fill_agents_only ]"
check "policy: default-max-age on an all vhost: says how to reach every visitor" \
  "pol_msg policy_fill_agents_only | grep -q 'agents only unless the rule itself says scope=all'"

# 9g. nginx: a server block's own list replaces the http block's (the
# server blocks come from an included file); dropping an inherited off rule
# is a warning, keeping it a note.
mkdir -p "$A/sites"
cat > "$A/nginx-merge.conf" <<EOF
load_module modules/ngx_pagespeed_module.so;
http {
  pagespeed on;
  pagespeed DaemonVolumePath $A/vol/cache;
  pagespeed AgentOptimize on;
  pagespeed DaemonHtmlCache serve-cached-html;
  pagespeed LogDir $A/logs;
  pagespeed DaemonHtmlCachePolicy /pz-cart/* off;
  include $A/sites/*.conf;
}
EOF
cat > "$A/sites/shop.conf" <<'EOF'
server {
  listen 80;
  server_name shop.example;
  pagespeed DaemonHtmlCachePolicy /pz-blog/* grace=60;
  location /static/ { root /var/www; }
}
server {
  listen 80;
  server_name keep.example;
  pagespeed DaemonHtmlCachePolicy /pz-cart/* off;
  pagespeed DaemonHtmlCachePolicy /pz-blog/* grace=60;
}
EOF
run_conf nginx "$A/nginx-merge.conf"
check "policy: nginx http -> server: D16 warns policy_inherited_off_dropped" "[ \"\$(field D16 '\"\\(.status) \\(.code)\"')\" = 'warn policy_inherited_off_dropped' ]"
check "policy: nginx http -> server: names the virtual host and the dropped rule" \
  "pol_msg policy_inherited_off_dropped | grep -q '^shop.example replaces the 1 rules inherited from the server level with its own 1; these inherited off rules no longer apply there: rule 0:[0-9a-f]\\{8\\} at .*nginx-merge.conf:8\$'"
check "policy: nginx http -> server: a list that keeps the off rule is a note" \
  "pol_msg policy_inherited_replaced | grep -q '^keep.example replaces the 1 rules'"
no_pattern "policy: nginx merge"

# A rule inside a location block is refused.
printf 'server {\n  server_name loc.example;\n  location /x {\n    pagespeed DaemonHtmlCachePolicy /pz-loc/* off;\n  }\n}\n' > "$A/sites/zloc.conf"
run_conf nginx "$A/nginx-merge.conf"
check "policy: nginx location: refused" "pol_msg policy_rule_refused | grep -q 'zloc.conf:4 is refused: .*not in a location block'"
rm -f "$A/sites/zloc.conf"

# 9h. Apache: a <VirtualHost> list replaces the global one.
cat > "$A/apache-merge.conf" <<EOF
LoadModule pagespeed_module /x/mod_pagespeed.so
ModPagespeed on
ModPagespeedDaemonVolumePath $A/vol/cache
ModPagespeedAgentOptimize on
ModPagespeedDaemonHtmlCache serve-cached-html
ModPagespeedLogDir $A/logs
ModPagespeedDaemonHtmlCachePolicy /pz-cart* off
ModPagespeedDaemonHtmlCachePolicy /pz-account/* off
<IfModule pagespeed_module>
<VirtualHost *:80>
  ServerName shop.example
  ModPagespeedDaemonHtmlCachePolicy /pz-account/* off
  ModPagespeedDaemonHtmlCachePolicy /pz-blog/* grace=60
  <Location /admin>
    ModPagespeedDaemonHtmlCachePolicy /pz-admin* off
  </Location>
</VirtualHost>
</IfModule>
<VirtualHost *:80>
  ServerName other.example
  ModPagespeedDaemonHtmlCachePolicy "/pz-two words" off
</VirtualHost>
EOF
run_conf apache "$A/apache-merge.conf"
check "policy: apache global -> VirtualHost: dropped off rule warned" \
  "pol_msg policy_inherited_off_dropped | grep -q '^shop.example replaces the 2 rules inherited from the server level with its own 2; these inherited off rules no longer apply there: rule 0:[0-9a-f]\\{8\\} at .*apache-merge.conf:7\$'"
check "policy: apache <Location>: refused" "pol_msg policy_rule_refused | grep -q 'apache-merge.conf:15 is refused: .*not in <location>'"
check "policy: apache: a quoted pattern with a space: the module's refusal" \
  "pol_msg policy_rule_refused | grep -q 'apache-merge.conf:21 (other.example) is refused: the pattern holds a space or a control character'"
check "policy: apache: D16 fails on the refused line" "[ \"\$(field D16 '.code')\" = policy_rule_refused ]"
no_pattern "policy: apache merge"
# A rule inside an Apache <Macro> is read where a Use expands it, where the
# module accepts it: never reported as refused at the macro's own line.
cat > "$A/apache-macro.conf" <<EOF
LoadModule pagespeed_module /x/mod_pagespeed.so
ModPagespeed on
ModPagespeedDaemonVolumePath $A/vol/cache
ModPagespeedAgentOptimize on
ModPagespeedDaemonHtmlCache serve-cached-html
ModPagespeedLogDir $A/logs
<Macro PzShop \$host>
  <VirtualHost *:80>
    ServerName \$host
    ModPagespeedDaemonHtmlCachePolicy /pz-cart* off
  </VirtualHost>
</Macro>
<Macro PzRules>
  ModPagespeedDaemonHtmlCachePolicy /pz-account/* off
</Macro>
<VirtualHost *:80>
  ServerName plain.example
  ModPagespeedDaemonHtmlCachePolicy /pz-blog/* default-max-age=600
</VirtualHost>
EOF
run_conf apache "$A/apache-macro.conf"
check "policy: apache <Macro>: a rule there is not refused" "[ -z \"\$(pol_msg policy_rule_refused)\" ]"
check "policy: apache <Macro>: D16 does not fail" "[ \"\$(field D16 '.status')\" != fail ]"
check "policy: apache <Macro>: a note says what was not read" \
  "pol_msg policy_macro_skipped | grep -q '^2 DaemonHtmlCachePolicy line(s) and 1 <VirtualHost> block(s) inside an Apache <Macro> (the first at .*apache-macro.conf:8) were not read'"
no_pattern "policy: apache macro"
run_conf apache "$A/apache-macro.conf" --html-cache-path /pz-cart/1
check "html-cache-path: a <VirtualHost> inside a <Macro> is not a virtual host" \
  "[ \"\$(echo \"\$OUT\" | jq -r '[.html_cache_path.vhosts[].vhost] | join(\",\")')\" = 'plain.example' ]"
check "html-cache-path: what a <Macro> held is reported as not read" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.macro_skipped | \"\\(.rules) \\(.vhosts)\"')\" = '2 1' ]"
OUT=$(PAGESPEED_DOCTOR_STATS_FILE="$A/stats.json" PAGESPEED_DOCTOR_PROC_ROOT="$A/proc" \
  sh "$DOCTOR" --server apache --config "$A/apache-macro.conf" --html-cache-path /pz-cart/1 2>/dev/null)
check "html-cache-path: human output notes what a <Macro> held" \
  "echo \"\$OUT\" | grep -q '^  note: 2 DaemonHtmlCachePolicy line(s) and 1 <VirtualHost> block(s) inside an Apache <Macro>'"
run_conf nginx "$A/nginx-merge.conf" --html-cache-path /pz-cart/1
check "html-cache-path: no <Macro>: macro_skipped is null" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.macro_skipped')\" = null ]"

# 9i. --html-cache-path: per virtual host, the matching rule and what the
# path resolves to; nothing else runs.
run_conf nginx "$A/nginx-merge.conf" --html-cache-path /PZ-CART/1
check "html-cache-path: one entry per server block" "[ \"\$(echo \"\$OUT\" | jq '.html_cache_path.vhosts | length')\" = 2 ]"
check "html-cache-path: no checks run" "[ \"\$(echo \"\$OUT\" | jq '.checks')\" = null ] && [ ! -e '$STUB_MARK' ]"
check "html-cache-path: the vhost that dropped the off rule: no rule, agents, auto grace" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.vhost) \\(.rule) \\(.off) \\(.scope) \\(.grace_s) \\(.grace_auto)\"')\" = 'shop.example null null agents 3600 true' ]"
check "html-cache-path: the vhost that kept it: rule 0, rule_off" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[1] | \"\\(.vhost) \\(.rule.index) \\(.rule.keys) \\(.off)\"')\" = 'keep.example 0 off rule_off' ]"
check "html-cache-path: the rule id is the module's" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[1].rule.id')\" = \"\$(printf '%s' '/pz-cart/* off' | sha256sum | cut -c1-8)\" ]"
run_conf nginx "$A/nginx-merge.conf" --html-cache-path='/pz-blog/a;jsessionid=1'
check "html-cache-path: a ; path: the rule matches, its keys are ignored" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.rule.index) \\(.positive_ignored) \\(.grace_s)\"')\" = '0 true 3600' ]"
# A backslash in the path reaches the resolver as given: awk -v would read
# \n in it as a newline and resolve a path without a backslash.
run_conf nginx "$A/nginx-merge.conf" --html-cache-path '/pz-blog/a\nb'
check "html-cache-path: a \\ path is echoed as given" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.path')\" = '/pz-blog/a\\nb' ]"
check "html-cache-path: a \\ path: the rule matches, its keys are ignored" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.rule.index) \\(.positive_ignored) \\(.grace_s)\"')\" = '0 true 3600' ]"
run_conf nginx "$A/nginx-merge.conf" --html-cache-path '/pz-blog/a;b'
check "html-cache-path: a ; path is echoed as given" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.path')\" = '/pz-blog/a;b' ]"
check "html-cache-path: a ; path with no = : the rule's keys are ignored" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.rule.index) \\(.positive_ignored) \\(.grace_s)\"')\" = '0 true 3600' ]"
OUT=$(sh "$DOCTOR" --server nginx --config "$A/nginx-merge.conf" --html-cache-path /pz-blog/a 2>/dev/null); rc=$?
check "html-cache-path: human output exits 0" "[ $rc = 0 ]"
check "html-cache-path: human output names the rule and the resolved grace" \
  "echo \"\$OUT\" | grep -q '^    rule 0:[0-9a-f]\\{8\\} \\[grace=60\\] at .*shop.conf:4\$' && echo \"\$OUT\" | grep -q '^    resolved: scope agents, grace 60 s, never served past DaemonHtmlCacheMaxAge 3600 s\$'"
check "html-cache-path: human output: no rule pattern" "! echo \"\$OUT\" | grep -q '/pz-[a-z]*/\\*'"
# A rule's default-max-age: the lifetime and who such pages are answered to.
agent_conf "${serve_html[@]}" "DaemonHtmlCacheMaxAge 300" "DaemonHtmlCachePolicy /pz-blog/* default-max-age=600" \
  "DaemonHtmlCachePolicy /pz-docs/* default-max-age=60,scope=all" "DaemonHtmlCachePolicy /pz-news/* default-max-age=0"
run_conf nginx "$A/agent.conf" --html-cache-path /pz-blog/a
check "html-cache-path: default-max-age: the lifetime, agents only" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.default_max_age_s) \\(.default_max_age_scope)\"')\" = '600 agents' ]"
run_conf nginx "$A/agent.conf" --html-cache-path /pz-docs/a
check "html-cache-path: default-max-age with scope=all: every visitor" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.default_max_age_s) \\(.default_max_age_scope)\"')\" = '60 all' ]"
run_conf nginx "$A/agent.conf" --html-cache-path /pz-news/a
check "html-cache-path: default-max-age=0" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0] | \"\\(.default_max_age_s) \\(.default_max_age_scope)\"')\" = '0 null' ]"
run_conf nginx "$A/agent.conf" --html-cache-path /pz-other
check "html-cache-path: no rule: no default-max-age" \
  "[ \"\$(echo \"\$OUT\" | jq -r '.html_cache_path.vhosts[0].default_max_age_s')\" = null ]"
OUT=$(sh "$DOCTOR" --server nginx --config "$A/agent.conf" --html-cache-path /pz-blog/a 2>/dev/null)
check "html-cache-path: human output: the capped default lifetime" \
  "echo \"\$OUT\" | grep -q '^    default-max-age=600: pages the origin sent no caching header for are stored with this lifetime (capped at 300 s) and answered to agents only\$'"
sh "$DOCTOR" --server nginx --config "$A/nginx-merge.conf" --html-cache-path pz >/dev/null 2>&1; rc=$?
check "html-cache-path: a path without a leading / is refused (exit 3)" "[ $rc = 3 ]"

# The optimizer's own directory keeps its owner. The doctor told the operator
# to give it to the web server user, after which the optimizer did not start.
# Every printed command is run here as printed, in the printed order.
O=/var/cache/pagespeed-optimizer/v4
getent group pagespeed >/dev/null || groupadd -r pagespeed
id pagespeed >/dev/null 2>&1 || useradd -r -g pagespeed -s /usr/sbin/nologin pagespeed
id www-data >/dev/null 2>&1 || useradd -r www-data
cat > "$W/bin/dpkg-query" <<'STUB'
#!/bin/sh
for a in "$@"; do [ "$a" = pagespeed-optimizer ] && echo "install ok installed 2.14.0"; done
STUB
cat > "$W/bin/systemctl" <<'STUB'
#!/bin/sh
echo "$*" >> "$STUB_CALLS"
case "$*" in
  "show -p User pagespeed-optimizer") echo User=pagespeed ;;
  "is-active --quiet pagespeed-optimizer") [ ! -e "$STUB_CALLS.down" ] ;;
esac
STUB
chmod +x "$W/bin/dpkg-query" "$W/bin/systemctl"
export STUB_CALLS="$W/calls"
made_systemd=0; [ -d /run/systemd/system ] || { mkdir -p /run/systemd/system; made_systemd=1; }
mkdir -p "$W/oc" "$W/run"; chown www-data: "$W/oc"; chmod 755 "$W"
python3 -c 'import socket,sys; socket.socket(socket.AF_UNIX).bind(sys.argv[1])' "$W/run/notify.sock" 2>/dev/null ||
  perl -MIO::Socket::UNIX -e 'IO::Socket::UNIX->new(Local => $ARGV[0], Listen => 1) or die' "$W/run/notify.sock"
chown pagespeed:pagespeed "$W/run" "$W/run/notify.sock"; chmod 750 "$W/run"; chmod 660 "$W/run/notify.sock"
optimizer_reset() { # the state the packages leave, with www-data outside the group
  gpasswd -d www-data pagespeed >/dev/null 2>&1; rm -f "$STUB_CALLS" "$STUB_CALLS.down"
  rm -rf "$O"; mkdir -p "$O"; : > "$O/cache-10-abc.vol"; chmod 660 "$O/cache-10-abc.vol"
  chown -R pagespeed:pagespeed "$O"; chmod 3770 "$O"
}
optimizer_conf() { # FILE_CACHE_PATH VOLUME_PATH [no-socket]
  { printf 'user www-data;\nload_module modules/ngx_pagespeed_module.so;\npagespeed on;\npagespeed FileCachePath %s;\npagespeed DaemonVolumePath %s;\n' "$1" "$2"
    [ -n "${3:-}" ] || printf 'pagespeed DaemonSocketPath %s/run/notify.sock;\n' "$W"; } > "$W/opt.conf"
}
commands() { echo "$OUT" | jq -r '.checks[] | .fix.commands[]? | select(.mutates) | .command' | grep -v '^apt install'; }
follow() { commands > "$W/cmds"; while IFS= read -r c; do echo "    follow: $c"; bash -c "$c" </dev/null >/dev/null 2>&1; done < "$W/cmds"; }
# shellcheck disable=SC2329 # called from the eval in check
usable() { # by the optimizer and by the web server
  runuser -u pagespeed -- test -w "$O" && runuser -u pagespeed -- test -w "$O/cache-10-abc.vol" &&
    runuser -u www-data -- test -w "$O/cache-10-abc.vol" && runuser -u www-data -- test -w "$W/run/notify.sock"
}
# shellcheck disable=SC2329 # called from the eval in check
owners() { find "$O" -printf '%u\n' | sort -u | tr '\n' ' '; }

# shellcheck disable=SC2329 # called from the eval in check
no_owner_finding() { # a full disk of the test host is not what is tested here
  case "$(field D11 '.code // ""')" in ""|null|cache_disk_full) return 0 ;; esac
  return 1
}

optimizer_reset; optimizer_conf "$W/oc" "$O/cache"; run nginx "$W/opt.conf"
check "optimizer dir, no group: D12 names the cause" "[ \"\$(field D12 '.code')\" = user_not_in_group ]"
check "optimizer dir, no group: D11 points to D12, without a command" \
  "[ \"\$(field D11 '.code')\" = optimizer_dir_needs_group ] && [ \"\$(field D11 '.fix.commands | length')\" = 0 ] && field D11 .fix.hint | grep -q 'See D12'"
follow
check "optimizer dir, no group: all commands followed: owner kept" "[ \"\$(owners)\" = 'pagespeed ' ]"
check "optimizer dir, no group: all commands followed: both can use it" usable
run nginx "$W/opt.conf"
check "optimizer dir, no group: nothing left to repair" "[ -z \"\$(commands)\" ]"

optimizer_reset; optimizer_conf "$W/oc" "$O/cache" no-socket; run nginx "$W/opt.conf"; follow
check "optimizer dir, no socket path: the group command comes from D11" "grep -q '^usermod' '$W/cmds' && [ \"\$(owners)\" = 'pagespeed ' ]"

# Who followed the old advice gets a way back, whether or not the user was added to the group after it.
for joined in no yes; do
  optimizer_reset; optimizer_conf "$W/oc" "$O/cache"; chown -R www-data: "$O"; : > "$STUB_CALLS.down"
  [ $joined = no ] || usermod -a -G pagespeed www-data
  run nginx "$W/opt.conf"
  check "owner changed, joined=$joined: D11 says so" "[ \"\$(field D11 '\"\\(.status) \\(.code)\"')\" = 'fail optimizer_dir_wrong_owner' ]"
  follow
  check "owner changed, joined=$joined: all commands followed: owner back" "[ \"\$(owners)\" = 'pagespeed ' ]"
  check "owner changed, joined=$joined: all commands followed: both can use it" usable
  check "owner changed, joined=$joined: the optimizer is restarted" "grep -q '^restart pagespeed-optimizer' '$STUB_CALLS'"
done
# Only the volume was given away (a restart of the machine repairs the directory itself).
optimizer_reset; usermod -a -G pagespeed www-data; chown www-data: "$O/cache-10-abc.vol"; run nginx "$W/opt.conf"; follow
check "volume owner changed: owner back" "[ \"\$(owners)\" = 'pagespeed ' ]"

optimizer_reset; usermod -a -G pagespeed www-data; : > "$O/left-by-root"; run nginx "$W/opt.conf"; follow
check "root-owned file in the optimizer dir: never given to the web server user" "! owners | grep -q www-data && ! grep -q www-data '$W/cmds'"

# The configured paths are symbolic links: the commands name what they point to.
optimizer_reset; usermod -a -G pagespeed www-data; ln -sfn "$O" "$W/olink"; mkdir -p "$W/oc3"; ln -sfn "$W/oc3" "$W/oc3link"
optimizer_conf "$W/oc3link" "$W/olink/cache"; chown -R www-data: "$O"; run nginx "$W/opt.conf"
check "symbolic link: D11 sees the wrong owner" "[ \"\$(field D11 .code)\" = optimizer_dir_wrong_owner ]"
follow
check "symbolic link: optimizer dir given back, both can use it" "[ \"\$(owners)\" = 'pagespeed ' ] && usable"
check "symbolic link: the web server's own cache dir is repaired too" "[ \"\$(stat -c %U '$W/oc3')\" = www-data ]"
optimizer_reset; usermod -a -G pagespeed www-data; chown www-data: "$O/cache-10-abc.vol"; run nginx "$W/opt.conf"; follow
check "symbolic link: volume owner changed: owner back" "[ \"\$(owners)\" = 'pagespeed ' ]"
rm -f "$W/olink" "$W/oc3link"

# Repaired with only a chgrp: the optimizer can write the volume, and still
# refuses to start on a volume it does not own.
optimizer_reset; optimizer_conf "$W/oc" "$O/cache"; usermod -a -G pagespeed www-data; chown www-data:pagespeed "$O/cache-10-abc.vol"; run nginx "$W/opt.conf"
check "volume of another owner, writable for the group: D11 says so" "[ \"\$(field D11 .code)\" = optimizer_dir_wrong_owner ]"
follow
check "volume of another owner, writable for the group: owner back" "[ \"\$(owners)\" = 'pagespeed ' ]"
# Files the optimizer never touches, and the records any group member may own.
optimizer_reset; usermod -a -G pagespeed www-data; : > "$O/notes.txt"; chmod 600 "$O/notes.txt"
SITE=$(printf '%064d' 0); : > "$O/cache.purge-epoch.$SITE"; : > "$O/cache.html-trip.$SITE"; chown www-data:pagespeed "$O"/cache.*
run nginx "$W/opt.conf"
check "files that are not the optimizer's: no finding" "no_owner_finding && [ -z \"\$(commands)\" ]"
# The module's own list of integrity hashes keeps its owner in the repair.
optimizer_reset; optimizer_conf "$O" "$O/cache"; usermod -a -G pagespeed www-data; chown www-data: "$O/cache-10-abc.vol"
: > "$O/integrity-pins.v2"; run nginx "$W/opt.conf"; follow
check "shared directory: the volume is given back, the hash list is not" \
  "[ \"\$(stat -c %U '$O/cache-10-abc.vol')\" = pagespeed ] && [ \"\$(stat -c %U '$O/integrity-pins.v2')\" = root ]"
# The web server's own cache beside the optimizer's directory is the web server's.
M=/var/cache/pagespeed-optimizer/module
optimizer_reset; mkdir -p "$M"; chown www-data: "$M"; chmod 755 "$M"; usermod -a -G pagespeed www-data; optimizer_conf "$M" "$O/cache"; run nginx "$W/opt.conf"
check "the module's cache beside the optimizer's: no finding" "no_owner_finding && [ -z \"\$(commands)\" ]"
chown root: "$M"; run nginx "$W/opt.conf"; follow
check "the module's cache beside the optimizer's: repaired for the web server" "[ \"\$(stat -c %U '$M')\" = www-data ] && [ \"\$(owners)\" = 'pagespeed ' ]"
rm -rf "$M"
# The service runs without its socket: D12 stops at the socket, so D11 has the command.
optimizer_reset; optimizer_conf "$W/oc" "$O/cache"; mv "$W/run/notify.sock" "$W/run/away"; run nginx "$W/opt.conf"
check "no socket, no group: the group command is printed" "[ \"\$(field D12 .code)\" = worker_unreachable ] && commands | grep -q '^usermod'"
mv "$W/run/away" "$W/run/notify.sock"

# A cache path above the optimizer's directory: no command may reach into it.
optimizer_reset; optimizer_conf /var/cache "$O/cache"; run nginx "$W/opt.conf"; follow
check "cache path above the optimizer dir: owner kept" "[ \"\$(owners)\" = 'pagespeed ' ] && [ \"\$(stat -c %U /var/cache)\" = root ]"

# Two findings keep both commands.
optimizer_reset; mkdir -p "$W/oc2"; optimizer_conf "$W/oc2" "$O/cache" no-socket; run nginx "$W/opt.conf"; follow
check "two directories: both repaired" "[ \"\$(stat -c %U '$W/oc2')\" = www-data ] && usable"

optimizer_reset; rm -rf "$O"; optimizer_conf "$W/oc" "$O/cache"; run nginx "$W/opt.conf"
check "optimizer dir missing: not to be made for the web server user" \
  "field D03 .fix.hint | grep -q 'do not create it' && field D11 .fix.hint | grep -q 'do not create it' && ! echo \"\$OUT\" | grep -q \"Create $O\""
TF=/usr/lib/tmpfiles.d/pagespeed-optimizer.conf
if [ ! -e "$TF" ]; then
  mkdir -p "${TF%/*}"; printf 'd     %s 3770 pagespeed pagespeed -   -\n' "$O" > "$TF"; run nginx "$W/opt.conf"
  check "optimizer dir missing, package rule present: D11 has the command and comes first" \
    "[ \"\$(field D11 .status)\" = fail ] && commands | grep -q '^systemd-tmpfiles --create $TF && systemctl reset-failed'"
  optimizer_conf "$W/oc" /var/cache/pagespeed-optimizer/v0/cache; run nginx "$W/opt.conf"
  check "optimizer dir of an older version missing: not made again" "! commands | grep -q tmpfiles && field D11 .fix.hint | grep -q 'names the directory it uses now'"
  rm -f "$TF"
fi
rm -f "$W/bin/dpkg-query" "$W/bin/systemctl"; [ $made_systemd = 0 ] || rmdir /run/systemd/system

[ "$fail" = 0 ] && echo "ALL PASS (defects)" || echo "SOME FAILED (defects)"
exit "$fail"
