#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/serving_path.sh: a temporary git repository with a root
# commit and one child commit per case, plus four checks on the real tree:
#   - the copies of today's positive lists match pipeline-pr.yml,
#   - every docs-lane path is off the serving path,
#   - no tools/ci/ script the lanes reach is on the not-serving list
#     (closure; comment lines do not count),
#   - the new rule never says false where today's filter says true.
#
# Run: tools/ci/test_serving_path.sh

# shellcheck disable=SC2016,SC2154  # literal ${serving} text; OLD_* are set by eval
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "${HERE}/../.." && pwd)"
SP="${HERE}/serving_path.sh"
DOCS="${HERE}/docs_only.sh"
WF="${ROOT}/.github/workflows/pipeline-pr.yml"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
REPO="${WORK}/repo"
ERRF="${WORK}/stderr.txt"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# case_repo <op>...: a root commit with src/a.cc, net/a.cc, docs/a.md and
# README.md, then one commit applying each op: `add:<path>`, `rm:<path>` or
# `mv:<from>:<to>`. Sets BASE (the root) and TIP.
case_repo() {
  local op a b
  rm -rf "${REPO}"
  git init -q "${REPO}"
  git -C "${REPO}" config user.email t@example.invalid
  git -C "${REPO}" config user.name t
  mkdir -p "${REPO}/src" "${REPO}/docs" "${REPO}/net"
  seq 1 40 > "${REPO}/src/a.cc"
  seq 1 40 > "${REPO}/net/a.cc"
  echo x > "${REPO}/docs/a.md"
  echo x > "${REPO}/README.md"
  git -C "${REPO}" add -A
  git -C "${REPO}" commit -q -m root
  BASE="$(git -C "${REPO}" rev-parse HEAD)"
  for op in "$@"; do
    case "${op}" in
      add:*)
        a="${op#add:}"
        mkdir -p "${REPO}/$(dirname "${a}")"
        echo "y${RANDOM}" >> "${REPO}/${a}" ;;
      rm:*)
        git -C "${REPO}" rm -q "${op#rm:}" ;;
      mv:*)
        a="${op#mv:}"; b="${a#*:}"; a="${a%%:*}"
        mkdir -p "${REPO}/$(dirname "${b}")"
        git -C "${REPO}" mv "${a}" "${b}" ;;
    esac
  done
  git -C "${REPO}" add -A
  git -C "${REPO}" commit -q --allow-empty -m change
  TIP="$(git -C "${REPO}" rev-parse HEAD)"
}

# run_sp [base] [head]: runs the classifier in the repository.
run_sp() { (cd "${REPO}" && bash "${SP}" "$@" 2>"${ERRF}"); }

val() { printf '%s\n' "$1" | sed -n "s/^$2=//p"; }

# expect <name> <serving> <nginx_sys> <apache_sys> <today_nginx> <today_apache> <op>...
expect() {
  local name="$1" s="$2" n="$3" a="$4" tn="$5" ta="$6" out got want
  shift 6
  case_repo "$@"
  out="$(run_sp "${BASE}" "${TIP}")"
  got="serving=$(val "${out}" serving) nginx_sys=$(val "${out}" nginx_sys) apache_sys=$(val "${out}" apache_sys) today_nginx=$(val "${out}" today_nginx_sys) today_apache=$(val "${out}" today_apache_sys)"
  want="serving=${s} nginx_sys=${n} apache_sys=${a} today_nginx=${tn} today_apache=${ta}"
  if [ "${got}" = "${want}" ]; then pass "${name}"; else fail "${name}: want ${want}, got ${got}"; fi
  # New implies old: the rule never narrows today's filter.
  if { [ "$(val "${out}" today_nginx_sys)" = true ] && [ "$(val "${out}" nginx_sys)" != true ]; } ||
    { [ "$(val "${out}" today_apache_sys)" = true ] && [ "$(val "${out}" apache_sys)" != true ]; }; then
    fail "${name}: the new rule is narrower than today's filter"
  fi
}

# --- Fixtures ----------------------------------------------------------------
#        name                          serv  ngx   apa   t-ngx t-apa  ops
expect "docs only"                     false false false false false  add:docs/x.md add:CHANGELOG.md
expect "test only"                     false false false false false  add:test/pagespeed/kernel/foo_test.cc add:test/net/x_test.cc
expect "serving C++"                   true  true  true  false false  add:net/instaweb/rewriter/image_rewrite_filter.cc
expect "serving C++ (today lists)"     true  true  true  true  true   add:net/instaweb/rewriter/domain_lawyer.cc
expect "kernel html"                   true  true  true  false false  add:pagespeed/kernel/html/html_parse.cc
expect "tools/ci script a lane calls"  true  true  true  false false  add:tools/ci/check_optimizer_pin_pair.py
expect "new unlisted tools/ci file"    true  true  true  false false  add:tools/ci/x.sh
expect "tools/ci lane diagnostics"     true  true  true  true  true   add:tools/ci/collect-systest-diagnostics.sh
expect ".github only"                  false false false false false  add:.github/workflows/pipeline-pr.yml add:.github/CODEOWNERS
expect "release script"                false false false false false  add:tools/ci/release_version.sh
expect "release script test twin"      false false false false false  add:tools/ci/test_release_unpaired_pin.sh add:tools/ci/testdata/x/y.txt
expect "sweep script"                  false false false false false  add:tools/ci/sweep-queued-runs.sh add:tools/ci/test_sweep_queued_runs.sh
expect "mixed docs and serving"        true  true  true  false false  add:docs/x.md add:net/instaweb/rewriter/x.cc
expect "mixed .github and release"     false false false false false  add:.github/workflows/ci.yml add:tools/ci/release_notes_section.py
expect "mixed exception and serving"   true  true  true  false false  add:tools/ci/release_version.sh add:tools/ci/x.sh
expect "apache port only"              true  false true  false true   add:pagespeed/apache/apache_rewrite_driver_factory.cc
expect "nginx port only"               true  true  false true  false  add:pagespeed/nginx/ngx_pagespeed.cc
expect "iis port only"                 true  false false false false  add:pagespeed/iis/x.cc add:test/iis/y.cc
expect "nginx runner script"           true  true  false true  false  add:test/system/run_nginx_tests.sh
expect "build definitions"             true  true  true  false false  add:MODULE.bazel
expect "bazelrc"                       true  true  true  false false  add:.bazelrc
expect "docker"                        true  true  true  false false  add:docker/x/Dockerfile
expect "install/nginx"                 true  true  true  false false  add:install/nginx/build.sh
expect "install/common"                true  true  true  false false  add:install/common/x
expect "test/system outside list"      true  true  true  false false  add:test/system/new_thing.py
expect "tools/rule-packs"              true  true  true  false false  add:tools/rule-packs/x.json
expect "tools/parity"                  true  true  true  false false  add:tools/parity/x.sh
expect "near name docsx/"              true  true  true  false false  add:docsx/a.txt
expect "near name tools/cix/"          true  true  true  false false  add:tools/cix/a.sh
expect "near name test/netx/"          true  true  true  false false  add:test/netx/a.cc
expect "new top-level directory"       true  true  true  false false  add:newdir/a.txt
expect "top-level non-markdown"        true  true  true  false false  add:GIT_COMMIT
expect "rename out of a serving path"  true  true  true  false false  mv:net/a.cc:docs/b.cc
expect "unit tests and corpora"        false false false false false  add:test/pagespeed/opt/x_test.cc add:tools/html-parse-corpus/a.html
expect "packaging and other ports"     false false false false false  add:packaging/a add:aspnetcore/b add:install/iis/c add:pagespeed/envoy/d

# --- Fail-closed inputs -------------------------------------------------------
case_repo add:docs/x.md
for c in "no base:" "unknown base:0123456789abcdef0123456789abcdef01234567" "unknown head:${BASE} 0123456789abcdef0123456789abcdef01234567"; do
  name="${c%%:*}"; args="${c#*:}"
  # shellcheck disable=SC2086
  out="$(run_sp ${args})"
  if [ "$(val "${out}" serving)" = true ] && [ "$(val "${out}" nginx_sys)" = true ] && [ "$(val "${out}" apache_sys)" = true ]; then
    pass "fail closed: ${name}"
  else
    fail "fail closed: ${name}: ${out}"
  fi
done
case_repo
out="$(run_sp "${BASE}" "${TIP}")"
if [ "$(val "${out}" serving)" = true ] && [ "$(val "${out}" nginx_sys)" = true ]; then pass "fail closed: empty diff"; else fail "fail closed: empty diff: ${out}"; fi
out="$(cd "${WORK}" && bash "${SP}" abc 2>/dev/null || true)"
if [ "$(val "${out}" serving)" = true ]; then pass "fail closed: not a repository"; else fail "fail closed: not a repository: ${out}"; fi

# --- The summary line ----------------------------------------------------------
case_repo add:net/instaweb/rewriter/image_rewrite_filter.cc
run_sp "${BASE}" "${TIP}" >/dev/null
if grep -qxF 'serving path: serving=true nginx_sys: would_run=true today_runs=false(differs) apache_sys: would_run=true today_runs=false(differs) paths=1 first_serving=net/instaweb/rewriter/image_rewrite_filter.cc' "${ERRF}"; then
  pass "summary line"
else
  fail "summary line: $(cat "${ERRF}")"
fi

# --- Today's lists match the workflow ----------------------------------------------
# The script carries copies of the positive lists of the diff step; a drifted
# copy would make the shadow line report the wrong "today".
for v in OLD_SERVING OLD_nginx_sys OLD_apache_sys; do
  eval "$(grep "^${v}=" "${SP}")"
done
if grep -qF "serving='${OLD_SERVING}'" "${WF}"; then pass "OLD_SERVING matches ${WF##*/}"; else fail "OLD_SERVING drifted from ${WF##*/}"; fi
if grep -qF 'grep -qE "^(${serving}|'"${OLD_nginx_sys}"')"' "${WF}"; then pass "OLD_nginx_sys matches ${WF##*/}"; else fail "OLD_nginx_sys drifted from ${WF##*/}"; fi
if grep -qF 'grep -qE "^(${serving}|'"${OLD_apache_sys}"')"' "${WF}"; then pass "OLD_apache_sys matches ${WF##*/}"; else fail "OLD_apache_sys drifted from ${WF##*/}"; fi

# --- The docs lane stays inside the not-serving list ---------------------------------
docs_ok=1
for p in docs/a/b.md changelog.d/x.md README.md CONTRIBUTING.md .oss-scanner/x.md .github/ISSUE_TEMPLATE/bug.md .github/pull_request_template.md; do
  case_repo "add:${p}"
  d="$(cd "${REPO}" && bash "${DOCS}" "${BASE}" "${TIP}" 2>/dev/null)"
  s="$(run_sp "${BASE}" "${TIP}")"
  if [ "${d}" != docs_only=true ]; then
    fail "docs-lane sample ${p} is not docs-only (${d})"
    docs_ok=0
  elif [ "$(val "${s}" serving)" != false ] || [ "$(val "${s}" nginx_sys)" != false ] || [ "$(val "${s}" apache_sys)" != false ]; then
    fail "docs-lane path ${p} is on the serving path"
    docs_ok=0
  fi
done
[ "${docs_ok}" = 1 ] && pass "docs-lane paths are off the serving path"

# --- tools/ci closure -----------------------------------------------------------------
# The tools/ci/ files reachable from the lanes (the steps of linux-build and of
# the system-test and conformance jobs, every file under test/system/, docker/
# and install/) must not be on the not-serving list. Text scan, to a fixed
# point; comment lines do not count (install/nginx/toolchain-images.lock names
# two release scripts in a comment).
eval "$(grep '^TOOLS_CI_EXCEPT=' "${SP}")"
closure_out="$(cd "${ROOT}" && python3 -I - "${TOOLS_CI_EXCEPT}" "${WF}" <<'PY'
import os, re, subprocess, sys
exc = re.compile(r"^tools/ci/(" + sys.argv[1] + ")")
wf = open(sys.argv[2]).read().split("\n")
JOBS = ["linux-build", "nginx-sys-tests", "nginx-conformance", "apache-sys-tests", "apache-conformance-halves", "apache-conformance", "conformance-ran-check"]

def job_block(name):
    out, on = [], False
    for ln in wf:
        if re.match(r"^  [A-Za-z0-9_-]+:\s*$", ln):
            on = ln.strip() == name + ":"
        elif re.match(r"^\S", ln):
            on = False
        if on:
            out.append(ln)
    return out

def code_lines(text_lines):
    return [l for l in text_lines if not l.lstrip().startswith("#")]

tracked = subprocess.check_output(["git", "ls-files"], text=True).split("\n")
ci_files = {p[len("tools/ci/"):]: p for p in tracked if p.startswith("tools/ci/") and p.count("/") == 2}
ref = re.compile(r"tools/ci/([A-Za-z0-9_.-]+)")
tok = re.compile(r"[A-Za-z0-9_.-]+")

def scan(lines, bare):
    found = set()
    for l in code_lines(lines):
        for m in ref.finditer(l):
            found.add(m.group(1))
        if bare:
            for t in tok.findall(l):
                if t in ci_files:
                    found.add(t)
    return {f for f in found if f in ci_files}

reach = set()
for j in JOBS:
    blk = job_block(j)
    if not blk:
        print("MISSING-JOB " + j)
    reach |= scan(blk, False)
for p in tracked:
    if p.startswith(("test/system/", "docker/", "install/")) and os.path.isfile(p):
        try:
            reach |= scan(open(p, errors="replace").read().split("\n"), False)
        except OSError:
            pass
todo = list(reach)
while todo:
    f = todo.pop()
    try:
        lines = open("tools/ci/" + f, errors="replace").read().split("\n")
    except OSError:
        continue
    for g in scan(lines, True):
        if g not in reach:
            reach.add(g)
            todo.append(g)
bad = sorted(f for f in reach if exc.match("tools/ci/" + f))
print("REACHED %d" % len(reach))
for f in bad:
    print("EXCEPT-REACHED " + f)
PY
)"
if grep -q '^MISSING-JOB' <<< "${closure_out}"; then
  fail "closure roots missing: $(printf '%s\n' "${closure_out}" | grep '^MISSING-JOB' | tr '\n' ' ')"
elif grep -q '^EXCEPT-REACHED' <<< "${closure_out}"; then
  fail "a not-serving tools/ci script is reachable from the lanes: $(printf '%s\n' "${closure_out}" | grep '^EXCEPT-REACHED' | tr '\n' ' ')"
elif ! grep -qE '^REACHED [1-9]' <<< "${closure_out}"; then
  fail "closure reached nothing: the scan is broken"
else
  pass "tools/ci closure: $(printf '%s\n' "${closure_out}" | grep '^REACHED') scripts reachable, none not-serving"
fi

if [ "${FAILS}" -ne 0 ]; then
  echo "${FAILS} failure(s)"
  exit 1
fi
echo "all serving_path tests passed"
