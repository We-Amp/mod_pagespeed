#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

# Preflight: most of the pull request checks that need no build, in one
# command, to run before a push. No Bazel, no Docker, no compiler. It does not
# replace CI: nothing is built, no unit test of the module runs, and clang-tidy
# is not covered (it needs the build's compilation database: tools/tidyup.sh).
# The one thing it may download is the pinned clang-format, on the first use
# of tools/format.sh. The unit tests of the system-test framework
# (framework-tests) take one to three minutes; the other checks run beside them.
#
#   tools/preflight.sh [--base REF] [--list] [--self-test] [--jobs N]
#
#   --base REF    what the branch is compared with (default origin/master, as
#                 last fetched: this script does not fetch). In a clone of a
#                 fork, use --base upstream/master.
#   --list        print the checks and the command each one runs
#   --self-test   test this script on throwaway repositories
#   --jobs N      how many checks run at a time (default 4, at least 1)
#
# Output, one line per check, in the order of the table below:
#
#   PASS|FAIL|NOT_RUN|NOTE <check-name> <seconds>s [reason]
#
# NOT_RUN  the check, or part of it, could not run here. It is not a pass.
# NOTE     a reminder to read; it does not fail the run.
#
# Then the output of every FAIL and of every NOTE, the counts, and
# `PREFLIGHT pass` or `PREFLIGHT fail`. Exit status: 0 pass, 1 fail, 2 bad
# arguments.
#
# The checks that compare the branch with its base read commits or tracked
# files; a new file counts once it is added to git. release-note uses this
# branch's copy of the gate; CI uses master's.
#
# PREFLIGHT_TIMEOUT: seconds one check may take before it fails (default 600).

# shellcheck disable=SC2016,SC2329  # the table below holds commands and names functions

# ---------------------------------------------------------------------------
# The checks. To add one, add a line: name, what it needs, command.
#
# The needs are comma-separated, "-" for none. A missing tool makes the check
# NOT_RUN; "pytest" means the Python module. Say "git" for a script that calls
# git: some of them take a failing git for an empty tree, so the check fails
# when git does not work. The command runs in the repository root and passes
# when it exits 0, unless it prints a line starting with SKIP. $BASE is the
# base ref. A command that is one word starting with check_ is a function
# below. Slow checks come first, so that they do not run alone at the end.
# ---------------------------------------------------------------------------
CHECKS='
framework-tests        pytest       python3 -m pytest test/system/pagespeed_test_framework -q
workflow-shape         git,python3  bash tools/ci/check-workflow-shape.sh
public-hygiene         git          bash tools/ci/check-public-hygiene.sh
cve-scan-tests         git,python3  python3 test/tools/dependency/cve_scan_test.py
html-mode-audit        git,python3  python3 -I tools/ci/check_daemon_html_mode_audit.py .
pytest-exit-status     git,python3  bash tools/ci/check_pytest_exit_status.sh
uncommitted            -            check_uncommitted
whitespace             -            check_whitespace
release-note           -            check_release_note
changelog-lint         git,python3  python3 -I tools/changelog/assemble.py --lint --repo-root .
legacy-docs            git          sh tools/ci/check_legacy_docs.sh --base "$BASE" --head HEAD
module-lock-touched    -            check_module_lock
pinned-counts          -            check_pinned_counts
clang-format           python3      check_clang_format
clang-format-other     python3      check_clang_format_other
doc-versions           -            bash tools/ci/check_doc_commands.sh
tests-in-test-tree     git          bash tools/ci/check_tests_in_test_tree.sh
console-page-stamp     -            check_console_page
bazelrc-lang-flags     git,python3  python3 tools/assert-bazelrc-lang-flags.py
git-repo-vendored      git,python3  python3 tools/assert-git-repository-vendored.py
pin-checker-self-test  python3      check_pin_checker
doctor-tables          python3      python3 -I test/doctor/doctor_tables.py --check
serve-gap-tables       python3      python3 -I test/doctor/serve_gap_tables.py --check
sbom                   python3      python3 tools/generate-sbom.py --verify
module-versions        python3      python3 tools/check-module-versions.py
third-party-notices    python3      python3 tools/sbom/check-third-party-notices.py
ada-pin                python3      python3 tools/sbom/check-ada-pin.py
vex                    python3      python3 tools/ci/validate-vex.py sbom/
cve-data               git,python3  python3 tools/dependency/validate-deps.py
cve-scan               git,python3  python3 tools/dependency/cve_scan.py --snapshot tools/dependency/nvd-snapshot.json --severity medium --fail-on medium --json "$TMPDIR/cve-report.json"
envoy-deps-tests       python3      python3 test/tools/dependency/envoy_filter_deps_test.py
signing-key            git          check_signing_key
serf-removed           git          bash tools/assert-serf-removed.sh
workflow-permissions   git,python3  python3 -I tools/ci/check_reusable_permissions.py
ci-rot                 python3      python3 tools/ci/check_ci_rot.py
quarantine             python3      python3 -I tools/ci/check_quarantine.py
arch-paths             -            check_arch_paths
'

# ---------------------------------------------------------------------------
# Tests that pin an exact count or list of something kept in another file.
# When the branch changes the first and not the second, pinned-counts prints
# the pin as it reads now. It cannot tell whether the pin is still right. A
# line that no longer matches any file is reported as out of date.
#
# Fields, separated by "~": the changed file (ERE), the changed lines that
# matter (ERE, empty for any), where the pin is (git pathspec), the pin (ERE).
# Never write a pinned number or list here: it is read from the test.
# ---------------------------------------------------------------------------
PINS='
^test/system/daemon_html/conformance_cases\.json$~~test/system/pagespeed_test_framework/daemon_html_conformance.py~^(LIVE_ROWS|MODE_AUDIT)_[A-Z0-9_]+ =
^test/system/daemon_html/conformance_cases\.json$~~test/system/nginx/skip_counts.txt~lane fixture daemon_html_conformance
^test/system/(automatic|nginx|system)/test_[^/]*\.py$~def test_|parametrize|skip~test/system/nginx/skip_counts.txt~^# Skipped cases
^pagespeed/kernel/util/statistics_logger\.cc$~~test/pagespeed/kernel/util/statistics_logger_test.cc~EXPECT_EQ\([0-9]+, parsed_var_data\.size
^pagespeed/system/prometheus_metrics\.cc$~"~test/pagespeed/system/testdata/prometheus_metrics.golden~^pagespeed_module_info
^test/pagespeed/system/testdata/message_templates\.tsv$~~pagespeed/system/console/src/lib/utils/message-template.test.ts~toHaveLength\([0-9]+\)
^test/net/instaweb/rewriter/testdata/option_context_goldens\.txt$~~test/net/instaweb/rewriter/option_context_test.cc~kExpectedGolden[A-Za-z]+ =
^test/pagespeed/tools/cli/testdata/.*\.conf$~~test/pagespeed/tools/cli/testdata/files.txt~^good/
^pagespeed/system/console/src/(App\.svelte|lib/routes\.ts)$~path:|label:|leaf:|nav-item~pagespeed/system/console/e2e/*.ts~(nav-item"\)\)|\(items\))\.toHaveCount\([0-9]+\)
'

# No pipefail: `... | grep -q` would then fail now and then, when grep leaves
# early. So a git call never feeds a pipe here: an empty list must mean
# "nothing there", never "git failed".
set -u
# Leave nothing in the tree: no compiled Python, no pytest cache.
export PYTHONDONTWRITEBYTECODE=1 PYTEST_ADDOPTS="-p no:cacheprovider"

# The last lines of a run that ends before its checks can.
cannot_run() {
  echo "0 passed, 1 failed, 0 not run, 0 with a note"
  echo "PREFLIGHT fail"
}

# Git exports GIT_DIR and more to its hooks, and they win over the current
# directory. Forget them before any other git call.
if ! GIT_ENV="$(git rev-parse --local-env-vars)"; then
  echo "preflight: git does not work here" >&2
  cannot_run
  exit 1
fi
for name in $GIT_ENV; do unset "$name"; done
# Checking must not write: git status and git diff would refresh the index, and
# take its lock, when a file was touched but not changed.
export GIT_OPTIONAL_LOCKS=0

SELF="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/$(basename "${BASH_SOURCE[0]}")"
REPO="$(dirname "$(dirname "$SELF")")"
BASE=origin/master
JOBS=4
TIMEOUT="${PREFLIGHT_TIMEOUT:-600}"
MODE=run
MERGE_BASE=""
CHANGED=""
DIFF=""
WORK=""
RESULT=/dev/null

# git with names and output that do not depend on the user's configuration.
g() { git -c core.quotePath=false -c color.ui=false -c diff.autoRefreshIndex=false "$@"; }

# ---------------------------------------------------------------------------
# Checks that are more than one command. Each runs in a shell of its own with
# a TMPDIR of its own: `exit 1` fails it, and these end it otherwise.
# ---------------------------------------------------------------------------
pass() { printf 'PASS %s\n' "$*" > "$RESULT"; exit 0; }
note() { printf 'NOTE %s\n' "$*" > "$RESULT"; exit 0; }
not_run() { printf 'NOT_RUN %s\n' "$*" > "$RESULT"; exit 0; }

# Sets CHANGED: the files that differ from the merge base, deleted ones and
# uncommitted edits included, one per line.
load_changed() {
  g diff --no-ext-diff --no-renames --name-only -z "$MERGE_BASE" > "$TMPDIR/changed" || exit 1
  if [ "$(tr -cd '\n' < "$TMPDIR/changed" | wc -c)" -ne 0 ]; then
    echo "a changed file has a line break in its name"
    exit 1
  fi
  CHANGED="$(tr '\0' '\n' < "$TMPDIR/changed")"
}

is_changed() { grep -qxF -- "$1" <<< "$CHANGED"; }

# Sets DIFF: the hunks of one file, without context.
load_diff() {
  g diff --no-ext-diff --no-renames -U0 "$MERGE_BASE" -- ":(top,literal)$1" > "$TMPDIR/diff" || exit 1
  DIFF="$(awk '/^@@ / {on = 1} on' "$TMPDIR/diff")"
}

# The line numbers of DIFF, on the "+" or the "-" side.
hunk_lines() {
  awk -v side="$1" '/^@@ / {
    for (i = 2; i <= 3; i++) if (substr($i, 1, 1) == side) {
      n = split(substr($i, 2), r, ","); count = (n > 1) ? r[2] : 1
      for (k = 0; k < count; k++) print r[1] + k
    }
  }' <<< "$DIFF"
}

# precommit_value HOOK KEY: a quoted value from .pre-commit-config.yaml.
precommit_value() {
  awk -v hook="$1" -v key="$2:" '
    $1 == "-" && $2 == "id:" {on = ($3 == hook); next}
    on && $1 == key {sub(/^[^:]*:[ \t]*/, ""); gsub(/^\047|\047$/, ""); print; exit}' .pre-commit-config.yaml
}

check_uncommitted() {
  g status --porcelain > "$TMPDIR/status" || exit 1
  [ -s "$TMPDIR/status" ] || exit 0
  head -n 20 "$TMPDIR/status"
  note "most checks read the working tree, so this result may not hold for the commits"
}

# Conflict markers fail everywhere. Trailing blanks fail where the pre-commit
# hook would flag them, which allows CRLF line ends; elsewhere they are a NOTE.
check_whitespace() {
  local exempt line file rc content="" found=0 bad=0 notes=0
  exempt="$(precommit_value trailing-whitespace exclude)"
  g -c core.whitespace=blank-at-eol,cr-at-eol,-blank-at-eof,-space-before-tab \
    diff --no-ext-diff --check "$BASE...HEAD" > "$TMPDIR/whitespace"
  rc=$?
  [ "$rc" -ne 0 ] || exit 0
  if [ "$rc" -ne 2 ]; then echo "git diff --check failed with status $rc"; exit 1; fi
  if [ -z "$exempt" ]; then
    echo "cannot read the trailing-whitespace exemptions from .pre-commit-config.yaml"
    exit 1
  fi
  # "FILE:LINE: trailing whitespace." is followed by the line itself.
  while IFS= read -r line || [ -n "$line" ]; do
    if [ -n "$content" ]; then content=""; continue; fi
    found=$((found + 1))
    case "$line" in
      *': leftover conflict marker') echo "$line"; bad=1 ;;
      *': trailing whitespace.')
        content=next
        file="${line%: trailing whitespace.}"
        if grep -qE -- "$exempt" <<< "${file%:*}"; then
          echo "$line (exempt from the commit hook)"
          notes=$((notes + 1))
        else
          echo "$line"
          bad=1
        fi
        ;;
      *) echo "not understood: $line"; bad=1 ;;
    esac
  done < "$TMPDIR/whitespace"
  [ "$found" -gt 0 ] || { echo "git reported a finding without naming it"; bad=1; }
  [ "$bad" -eq 0 ] || exit 1
  note "$notes line(s) with trailing blanks in files where the commit hook allows them"
}

check_release_note() {
  local branch
  branch="$(g branch --show-current)" || exit 1
  bash tools/ci/check_release_note.sh --base "$BASE" --head HEAD --head-ref "$branch" && exit 0
  # Fragments of several topics, and security entries, depend on the name.
  if [ -z "$branch" ] && bash tools/ci/check_release_note.sh \
      --base "$BASE" --head HEAD --head-ref landing/any > /dev/null 2>&1; then
    not_run "detached HEAD, and the verdict depends on the branch name"
  fi
  echo "A waiver in the pull request description is not seen here."
  exit 1
}

# Sets FILES: the .bzl files behind the module extensions this repository
# defines, all that they load included. The lock holds a digest over them.
load_extension_files() {
  local queue f label dir
  FILES=""
  queue="$(sed 's/^[[:space:]]*#.*//' MODULE.bazel | tr '\n' ' ' \
    | grep -oE 'use_(extension|repo_rule)\([[:space:]]*"(//|:)[^"]+"' \
    | sed -E 's/^[^"]*"//; s/"$//; s#^//##; s#^:##' | tr ':' '/' | tr '\n' ' ')"
  if [ -z "${queue// /}" ]; then
    echo "MODULE.bazel names no extension file of this repository; load_extension_files in tools/preflight.sh is out of date"
    exit 1
  fi
  while [ -n "${queue// /}" ]; do
    read -r f queue <<< "$queue"
    case " $FILES " in *" $f "*) continue ;; esac
    if [ ! -f "$f" ]; then
      echo "$f is an input of the lock and does not exist; load_extension_files in tools/preflight.sh is out of date, or a load is broken"
      exit 1
    fi
    FILES="$FILES $f"
    dir="$(dirname "$f")"
    for label in $(sed 's/^[[:space:]]*#.*//' "$f" | tr '\n' ' ' \
        | grep -oE '(^|[^A-Za-z_])load\([[:space:]]*"[^"]+"' | sed -E 's/^[^"]*"//; s/"$//'); do
      case "$label" in
        //*) queue="$queue $(tr ':' '/' <<< "${label#//}")" ;;
        :*) queue="$queue $dir/${label#:}" ;;
      esac
    done
  done
}

# Reads a MODULE.bazel; prints "LINE KIND" for every line that is not blank or
# a comment. The kind is that of the whole statement: "dep" for a dependency,
# an override, an extension, its tags and use_repo; "other" for the rest.
module_line_kinds() {
  awk '
    {
      s = $0
      gsub(/"([^"\\]|\\.)*"/, "S", s)
      sub(/#.*/, "", s)
      sub(/^[ \t]+/, "", s)
      if (s == "") next
      if (depth <= 0) {
        kind = "other"
        name = s
        sub(/[^A-Za-z0-9_.].*/, "", name)
        if (s ~ /^(bazel_dep|use_repo|include|[a-z_]+_override)[ \t]*\(/) kind = "dep"
        else if (s ~ /^[A-Za-z0-9_]+[ \t]*=[ \t]*use_(extension|repo_rule)[ \t]*\(/) {
          kind = "dep"
          own[name] = 1
        } else if (name in own || name ~ /^[A-Za-z0-9_]+\./) kind = "dep"
      }
      print NR, kind
      depth += gsub(/[(\[{]/, "", s) - gsub(/[])}]/, "", s)
    }'
}

# Prints the dependency lines among the changed lines of MODULE.bazel, or
# "other" when only other statements changed.
module_changes() {
  local side
  g ls-tree --name-only "$MERGE_BASE" -- MODULE.bazel > "$TMPDIR/listed" || exit 1
  : > "$TMPDIR/old"
  if [ -s "$TMPDIR/listed" ]; then
    g show "$MERGE_BASE:MODULE.bazel" > "$TMPDIR/old" || exit 1
  fi
  load_diff MODULE.bazel
  cp MODULE.bazel "$TMPDIR/new" || exit 1
  for side in old new; do
    module_line_kinds < "$TMPDIR/$side" > "$TMPDIR/$side.kinds"
  done
  hunk_lines - > "$TMPDIR/old.lines"
  hunk_lines + > "$TMPDIR/new.lines"
  for side in old new; do
    awk 'NR == FNR {want[$1] = 1; next} $1 in want {print $2}' "$TMPDIR/$side.lines" "$TMPDIR/$side.kinds"
  done | sort -u > "$TMPDIR/kinds"
}

check_module_lock() {
  local inputs="" f other="" settings=""
  load_changed
  if [ ! -f MODULE.bazel ]; then echo "no MODULE.bazel"; exit 1; fi
  load_extension_files
  for f in $FILES; do
    if is_changed "$f"; then inputs="$inputs $f"; fi
  done
  if is_changed MODULE.bazel; then
    module_changes
    if grep -qx dep "$TMPDIR/kinds"; then inputs="$inputs MODULE.bazel"; fi
    if grep -qx other "$TMPDIR/kinds"; then other=1; fi
  fi
  if is_changed .bazelversion; then settings=" .bazelversion"; fi
  if is_changed .bazelrc; then
    load_diff .bazelrc
    if grep -qE '^[+-][^#]*--registry' <<< "$DIFF"; then settings="$settings .bazelrc"; fi
  fi
  if [ -z "$inputs$other$settings" ]; then
    pass "compared: MODULE.bazel statements, loaded .bzl files, .bazelversion, --registry lines; none changed"
  fi
  if is_changed MODULE.bazel.lock; then
    pass "the lock changed too; only CI, with Bazel, can tell whether it is current"
  fi
  [ -z "$inputs$settings" ] || echo "Changed without MODULE.bazel.lock:$inputs$settings"
  cat <<EOF
Regenerate the lock and commit it if it changed:
  bazel mod deps --lockfile_mode=update
This compares files only and runs no Bazel; the real check, in CI, does.
EOF
  [ -z "$inputs" ] || exit 1
  [ -z "$settings" ] || note "the Bazel version or a registry changed, which can change the lock"
  note "MODULE.bazel changed, but no dependency line; the lock is probably still current"
}

# report_pins CHANGED_FILE HITS: prints the hits in files the branch leaves
# alone, and counts one reminder when there are any.
report_pins() {
  local line shown=0
  while IFS= read -r line; do
    if is_changed "${line%%:*}"; then continue; fi
    [ "$shown" -gt 0 ] || echo "$1 changed; check that these still hold:"
    shown=$((shown + 1))
    if [ "$shown" -gt 8 ]; then echo "  ..."; break; fi
    printf '  %s\n' "$line"
  done <<< "$2"
  [ "$shown" -eq 0 ] || reminders=$((reminders + 1))
}

# grep_tree ARGS: git grep into HITS; no match is fine, a failure is not.
grep_tree() {
  HITS="$(g grep -n "$@")"
  [ $? -le 1 ] || exit 1
}

out_of_date() {
  echo "tools/preflight.sh is out of date, update its pinned-counts part: $*"
  stale=$((stale + 1))
}

check_pinned_counts() {
  local tracked file lines where pin f hit patterns all reminders=0 stale=0
  local lint=test/net/instaweb/rewriter/inline_style_writers_lint.cc
  local list_pin='expect\([A-Z][A-Z_]{2,}[^;]*\.(toHaveLength|toBe)\([0-9]+\)'
  load_changed
  tracked="$(g ls-files)" || exit 1
  while IFS='~' read -r file lines where pin; do
    [ -n "$file" ] || continue
    grep -qE -- "$file" <<< "$tracked" || out_of_date "no tracked file matches $file"
    grep_tree -E -e "$pin" -- "$where"
    if [ -z "$HITS" ]; then out_of_date "nothing matches '$pin' in $where"; continue; fi
    all="$HITS"
    while IFS= read -r f; do
      [ -n "$f" ] || continue
      if [ -n "$lines" ]; then
        load_diff "$f"
        grep '^[+-]' <<< "$DIFF" | grep -qE -- "$lines" || continue
      fi
      report_pins "$f" "$all"
    done <<< "$(grep -E -- "$file" <<< "$CHANGED")"
  done <<< "$PINS"

  # A console list and the test beside it that pins the length of the list.
  grep_tree -lE -e "$list_pin" -- 'pagespeed/system/console/src/*.test.ts'
  [ -n "$HITS" ] || out_of_date "no console test pins the length of a list"
  # Which rewriter files contain a text, and how often. The texts are the
  # CountsOf("...") arguments of the test.
  patterns=""
  [ ! -f "$lint" ] || patterns="$(grep -oE 'CountsOf\("[^"]+"' "$lint" | sed -e 's/^CountsOf("//' -e 's/"$//' | sort -u)"
  [ -n "$patterns" ] || out_of_date "no CountsOf(\"...\") in $lint"
  grep -qE '^net/instaweb/rewriter/.*\.(cc|h)$' <<< "$tracked" || out_of_date "no sources in net/instaweb/rewriter/"
  while IFS= read -r f; do
    case "$f" in
      pagespeed/system/console/src/*.test.ts) ;;
      pagespeed/system/console/src/*.ts)
        grep_tree -E -e "$list_pin" -- ":(literal)${f%.ts}.test.ts"
        [ -z "$HITS" ] || report_pins "$f" "$HITS"
        ;;
      net/instaweb/rewriter/*.cc | net/instaweb/rewriter/*.h)
        [ -n "$patterns" ] || continue
        load_diff "$f"
        all=""
        while IFS= read -r hit; do
          [ -n "$hit" ] || continue
          grep_tree -F -e "CountsOf(\"$hit\"" -- "$lint"
          all="$all${all:+$'\n'}$HITS"
        done <<< "$(grep '^[+-]' <<< "$DIFF" | grep -oF -e "$patterns" | sort -u)"
        [ -z "$all" ] || report_pins "$f" "$all"
        ;;
    esac
  done <<< "$CHANGED"
  if [ $((reminders + stale)) -eq 0 ]; then pass "no known pin is affected, which is not proof"; fi
  note "$reminders pin(s) to look at, $stale out-of-date line(s) in this script"
}

# Sets CF to the pinned clang-format, which tools/format.sh finds or installs.
# One check at a time, because it may install.
load_formatter() {
  local out
  until mkdir "$WORK/formatter" 2> /dev/null; do sleep 0.2; done
  out="$(PRE_COMMIT_FROM_REF=HEAD PRE_COMMIT_TO_REF=HEAD tools/format.sh --check --changed 2>&1)"
  rmdir "$WORK/formatter"
  CF="$(sed -n 's/^format\.sh: using \(.*\) ([0-9.]*); scope=.*/\1/p' <<< "$out")"
  [ -z "$CF" ] || return 0
  printf '%s\n' "$out"
  case "$out" in *"ERROR: PIN="*) exit 1 ;; esac
  not_run "tools/format.sh found and could install no pinned clang-format"
}

# Writes $TMPDIR/ci-files: the files the clang-format step of the pull request
# checks, chosen by the two scripts that step uses.
load_ci_format_files() {
  local mode
  g diff --no-ext-diff --no-renames --name-status "$MERGE_BASE" > "$TMPDIR/status" || exit 1
  bash tools/ci/lint-select-scope.sh pull_request "$TMPDIR/status" 0 \
    "$TMPDIR/cc" "$TMPDIR/headers" "$TMPDIR/format" "$MERGE_BASE" > "$TMPDIR/scope" 2> "$TMPDIR/scope.err" \
    || { cat "$TMPDIR/scope.err"; exit 1; }
  mode="$(sed -n 's/^FORMAT_MODE=//p' "$TMPDIR/scope")"
  case "$mode" in
    full | changed) ;;
    *) echo "tools/ci/lint-select-scope.sh named no FORMAT_MODE"; exit 1 ;;
  esac
  FORMAT_MODE="$mode" FORMAT_LIST="$TMPDIR/format" \
    bash tools/ci/lint-format-select.sh > "$TMPDIR/ci-files" || exit 1
}

check_clang_format() {
  load_ci_format_files
  [ -s "$TMPDIR/ci-files" ] || pass "no changed file that CI format-checks"
  load_formatter
  if ! tr '\n' '\0' < "$TMPDIR/ci-files" | xargs -0 "$CF" --dry-run --Werror; then
    echo "To fix: PRE_COMMIT_FROM_REF=$MERGE_BASE tools/format.sh --changed"
    exit 1
  fi
  pass "$(grep -c . "$TMPDIR/ci-files") file(s)"
}

# The changed C/C++ files CI does not format-check (test/, base/, benchmark/).
# Many of them were never formatted as a whole, so only the changed lines
# count, and as a NOTE. Left out: what the pre-commit configuration keeps from
# clang-format (third_party/, generated files and pagespeed/iis, where the
# order of the Windows includes matters), the iis directories under test/ for
# the same reason, and files marked as generated.
check_clang_format_other() {
  local exclude f ranges out n=0 bad=0
  load_changed
  load_ci_format_files
  exclude="$(precommit_value clang-format exclude)"
  if [ -z "$exclude" ]; then
    echo "cannot read the clang-format exclude from .pre-commit-config.yaml"
    exit 1
  fi
  while IFS= read -r f; do
    [ -f "$f" ] || continue
    [[ "$f" =~ $exclude || "$f" == test/*/iis/* ]] && continue
    if grep -qxF -- "$f" "$TMPDIR/ci-files" || grep -q 'DO NOT EDIT BY HAND' "$f"; then continue; fi
    load_diff "$f"
    ranges="$(awk '/^@@ / {
      n = split(substr($3, 2), r, ","); count = (n > 1) ? r[2] : 1
      if (count > 0) printf "--lines=%d:%d ", r[1], r[1] + count - 1
    }' <<< "$DIFF")"
    [ -n "$ranges" ] || continue
    [ "$n" -gt 0 ] || load_formatter
    n=$((n + 1))
    # shellcheck disable=SC2086  # one word per line of the file
    out="$("$CF" --dry-run --Werror $ranges "$f" 2>&1)" && continue
    printf '%s\n' "$out"
    case "$out" in
      *clang-format-violations*) ;;
      *) echo "clang-format failed on $f"; exit 1 ;;
    esac
    bad=$((bad + 1))
    printf 'To fix: %q -i %s%q\n' "$CF" "$ranges" "$f"
  done <<< "$(grep -E '\.(c|cc|cpp|cxx|h|hh|hpp)$' <<< "$CHANGED")"
  [ "$bad" -eq 0 ] || note "$bad file(s) that CI does not format-check; each fix command is below"
  [ "$n" -gt 0 ] || pass "no other changed C/C++ files"
  pass "$n file(s), changed lines only"
}

# The stamp check of the generated console page. That the page lags its source
# between releases is by design, and CI compares the product facts with another
# repository; neither is looked at here.
check_console_page() {
  local f
  load_changed
  bash pagespeed/system/console/check-bundle-stamp.sh || exit 1
  for f in pagespeed/system/console/admin_console.html pagespeed/system/console/admin_console.html.srchash; do
    if is_changed "$f"; then
      echo "$f changed. Only a snapshot refresh does that."
      note "the branch changes the generated console page"
    fi
  done
}

check_signing_key() {
  bash tools/assert-repo-signing-key.sh || exit 1
  command -v gpg > /dev/null 2>&1 || not_run "in part: gpg is not installed, so the key id was not compared"
}

check_pin_checker() {
  python3 tools/ci/check_optimizer_pin_pair.py --self-test || exit 1
  pass "only the checker; the pin itself is checked in CI"
}

check_arch_paths() {
  local f files=()
  g ls-files -- 'install/*_in_container.sh' > "$TMPDIR/files" || exit 1
  while IFS= read -r f; do files+=("$f"); done < "$TMPDIR/files"
  if [ "${#files[@]}" -eq 0 ]; then echo "no install/*_in_container.sh files: update tools/preflight.sh"; exit 1; fi
  bash tools/ci/check_arch_paths.sh "${files[@]}" || exit 1
}

# ---------------------------------------------------------------------------
# The runner
# ---------------------------------------------------------------------------

# snapshot PID WITH_ROOT: writes $WORK/tree, "pid start-time" of every process
# below PID, and of PID itself when WITH_ROOT is 1.
snapshot() {
  local ps_pid
  ps -A -o pid= -o ppid= -o lstart= > "$WORK/ps" 2> /dev/null &
  ps_pid=$!
  wait "$ps_pid" 2> /dev/null
  awk -v root="$1" -v with_root="$2" -v skip="$ps_pid" '
    {
      pid[NR] = $1; parent[NR] = $2; start[NR] = $0
      sub(/^ *[0-9]+ +[0-9]+ +/, "", start[NR])
    }
    END {
      in_tree[root] = 1
      do {
        grew = 0
        for (i = 1; i <= NR; i++)
          if (!(pid[i] in in_tree) && (parent[i] in in_tree) && pid[i] != skip) {
            in_tree[pid[i]] = 1
            grew = 1
          }
      } while (grew)
      for (i = 1; i <= NR; i++)
        if ((pid[i] in in_tree) && (pid[i] != root || with_root)) print pid[i], start[i]
    }' "$WORK/ps" > "$WORK/tree"
}

# stop_tree PID WITH_ROOT: TERM, then KILL for what is left after 2 seconds.
# PID is this shell or a child of it, so only processes this run started are
# signalled. A process group number or a remembered pid may by now belong to
# someone else, so the KILL goes only to a pid with the same start time. What
# this cannot find survives: a process whose parent has already exited, or one
# started between the listing and the TERM.
stop_tree() {
  local pid start i=0 left=1
  snapshot "$1" "$2"
  [ -s "$WORK/tree" ] || return 0
  mv "$WORK/tree" "$WORK/stop"
  while read -r pid start; do kill -TERM "$pid" 2> /dev/null; done < "$WORK/stop"
  while [ "$left" -eq 1 ] && [ "$i" -lt 10 ]; do
    sleep 0.2
    i=$((i + 1))
    left=0
    while read -r pid start; do
      if kill -0 "$pid" 2> /dev/null; then left=1; fi
    done < "$WORK/stop"
  done
  [ "$left" -eq 1 ] || return 0
  while read -r pid start; do
    # shellcheck disable=SC2005,SC2046,SC2086,SC2116  # compare word by word
    if [ "$(echo $(ps -o lstart= -p "$pid" 2> /dev/null))" = "$(echo $start)" ]; then
      kill -KILL "$pid" 2> /dev/null
    fi
  done < "$WORK/stop"
}

cleanup() {
  [ -n "$WORK" ] || return 0
  stop_tree "$$" 0
  rm -rf "$WORK"
  WORK=""
}

on_signal() {
  trap '' HUP INT TERM
  echo "preflight: stopped by $1" >&2
  cleanup
  echo "PREFLIGHT fail"
  exit "$2"
}

resolve_base() {
  if ! MERGE_BASE="$(g merge-base "$BASE" HEAD 2> /dev/null)"; then
    echo "preflight: no common commit of '$BASE' and HEAD; run 'git fetch' or pass --base REF" >&2
    cannot_run
    return 1
  fi
}

# Prints the first of the comma-separated tools $1 that is missing.
missing_tool() {
  local tool
  for tool in ${1//,/ }; do
    case "$tool" in
      - | git) ;;
      # Run it: on macOS a stub answers for a Python that is not installed.
      python3) python3 -c '' > /dev/null 2>&1 || { echo python3; return; } ;;
      pytest) python3 -c 'import pytest' > /dev/null 2>&1 || { echo pytest; return; } ;;
      *) command -v "$tool" > /dev/null 2>&1 || { echo "$tool"; return; } ;;
    esac
  done
}

# run_one DIR NEEDS COMMAND: writes DIR/log, DIR/result (what a check_ function
# reports) and, last, DIR/status: "STATUS END-TIME REASON".
run_one() {
  local dir="$1" needs="$2" cmd="$3" missing rc status reason="" part
  mkdir "$dir/tmp"
  export TMPDIR="$dir/tmp"
  missing="$(missing_tool "$needs")"
  if [ -n "$missing" ]; then
    status=NOT_RUN
    reason="missing tool: $missing"
  elif [[ ",$needs," == *,git,* ]] && ! g ls-files -- MODULE.bazel > "$dir/log" 2>&1; then
    status=FAIL
    reason="git fails here"
  else
    # Only a function of this script can report a result of its own.
    RESULT=/dev/null
    if [[ "$cmd" =~ ^check_[a-z_]+$ ]]; then RESULT="$dir/result"; fi
    ( eval "$cmd" ) > "$dir/log" 2>&1 < /dev/null
    rc=$?
    if [ "$rc" -ne 0 ]; then
      status=FAIL
      reason="exit status $rc"
    elif [ -s "$dir/result" ]; then
      read -r status reason < "$dir/result"
    else
      status=PASS
      # A script, unittest and pytest each say in their own way what they skipped.
      part="$(grep -m 1 -E '^SKIP|^OK \(skipped=|[1-9][0-9]* skipped' "$dir/log")"
      if [ -n "$part" ]; then
        status=NOT_RUN
        reason="in part: $part"
      fi
    fi
  fi
  echo "$status $(date +%s) $reason" > "$dir/status.new"
  mv "$dir/status.new" "$dir/status"
}

# run_checks TABLE: runs it and prints the report. Returns 0 when nothing failed.
run_checks() {
  local name needs cmd i n=0 next=0 shown=0 running pid status end now reason kind
  local passed=0 failed=0 notes=0 not_run=0 not_run_names=""
  local names=() need=() cmds=() pids=() starts=() results=()
  while read -r name needs cmd; do
    [ -n "$name" ] || continue
    names+=("$name"); need+=("$needs"); cmds+=("$cmd"); n=$((n + 1))
  done <<< "$1"

  while [ "$shown" -lt "$n" ]; do
    now="$(date +%s)"
    running=0
    i=0
    while [ "$i" -lt "$next" ]; do
      pid="${pids[$i]}"
      if [ -n "$pid" ]; then
        if [ -f "$WORK/$i/status" ]; then
          wait "$pid" 2> /dev/null
          pids[i]=""
        elif [ $((now - starts[i])) -ge "$TIMEOUT" ]; then
          stop_tree "$pid" 1
          wait "$pid" 2> /dev/null
          echo "FAIL $now no result within ${TIMEOUT}s" > "$WORK/$i/status"
          pids[i]=""
        elif ! kill -0 "$pid" 2> /dev/null && [ ! -f "$WORK/$i/status" ]; then
          echo "FAIL $now ended without a result" > "$WORK/$i/status"
          pids[i]=""
        else
          running=$((running + 1))
        fi
      fi
      i=$((i + 1))
    done
    while [ "$next" -lt "$n" ] && [ "$running" -lt "$JOBS" ]; do
      mkdir "$WORK/$next"
      : > "$WORK/$next/log"
      starts[next]="$(date +%s)"
      run_one "$WORK/$next" "${need[$next]}" "${cmds[$next]}" &
      pids[next]=$!
      running=$((running + 1))
      next=$((next + 1))
    done
    while [ "$shown" -lt "$n" ] && [ -f "$WORK/$shown/status" ]; do
      read -r status end reason < "$WORK/$shown/status"
      name="${names[$shown]}"
      case "$status" in
        PASS) passed=$((passed + 1)) ;;
        NOTE) notes=$((notes + 1)) ;;
        NOT_RUN) not_run=$((not_run + 1)); not_run_names="${not_run_names:+$not_run_names, }$name" ;;
        *) status=FAIL; failed=$((failed + 1)) ;;
      esac
      results[shown]="$status"
      printf '%s %s %ss%s\n' "$status" "$name" "$((end - starts[shown]))" "${reason:+ $reason}"
      shown=$((shown + 1))
    done
    [ "$shown" -ge "$n" ] || sleep 0.2
  done

  for kind in FAIL NOTE; do
    i=0
    while [ "$i" -lt "$n" ]; do
      if [ "${results[$i]}" = "$kind" ]; then
        printf '\n--- %s ---\n' "${names[$i]}"
        cat "$WORK/$i/log"
      fi
      i=$((i + 1))
    done
  done
  printf '\n%s passed, %s failed, %s not run%s, %s with a note\n' "$passed" "$failed" "$not_run" \
    "${not_run_names:+ ($not_run_names)}" "$notes"
  if [ "$failed" -ne 0 ]; then echo "PREFLIGHT fail"; return 1; fi
  echo "PREFLIGHT pass"
}

list_checks() {
  local name needs cmd
  while read -r name needs cmd; do
    [ -n "$name" ] || continue
    [[ "$cmd" =~ ^check_[a-z_]+$ ]] && cmd="$cmd  (a function in tools/preflight.sh)"
    printf '%-22s %s\n' "$name" "$cmd"
  done <<< "$CHECKS"
}

# ---------------------------------------------------------------------------
# Self-test. It works on throwaway repositories in $WORK only.
# ---------------------------------------------------------------------------

self_test() {
  local top="$WORK" out rc skipped=0 untracked cases=0 bad=0 runs=0 fixes=0 fix="" line name needs cmd word files sig before both launch
  local real_git broken
  real_git="$(command -v git)"
  export GIT_CEILING_DIRECTORIES="$top"
  export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
  export GIT_AUTHOR_NAME="Ada Example" GIT_AUTHOR_EMAIL=ada@example.com
  export GIT_COMMITTER_NAME="Ada Example" GIT_COMMITTER_EMAIL=ada@example.com

  # say OK NAME: counts one case; OK is 1 when it holds.
  say() {
    cases=$((cases + 1))
    if [ "$1" = 1 ]; then echo "ok   $2"; return; fi
    bad=$((bad + 1))
    echo "FAIL $2 (exit $rc)"
    printf '%s\n' "$out" | sed 's/^/     | /'
  }
  # skip NAME REASON: a case that cannot run here is said, not dropped.
  skip() { skipped=$((skipped + 1)); echo "NOT_RUN $1: $2"; }
  # check NAME STATUS EXTENDED_REGEX_IN_OUTPUT...: about the last run.
  check() {
    local name="$1" want="$2" re ok=1 last=pass
    shift 2
    [ "$want" = 0 ] || last=fail
    if [ "$rc" -ne "$want" ] || [ "$(tail -n 1 <<< "$out")" != "PREFLIGHT $last" ]; then ok=0; fi
    for re in "$@"; do
      grep -qE -- "$re" <<< "$out" || { ok=0; echo "  missing: $re"; }
    done
    say "$ok" "$name"
  }
  # run TABLE: into $out and $rc, in the fixture repository.
  run() {
    runs=$((runs + 1))
    out="$(WORK="$top/run$runs"; mkdir "$WORK"; cd "$fix" && resolve_base && run_checks "$1")"
    rc=$?
  }
  # must COMMAND: a fixture that is not what it should be proves nothing.
  must() { "$@" || { echo "FAIL fixture: $*"; echo "preflight self-test: FAILED"; exit 1; }; }
  # The repository is named outright: git never searches for one.
  fgit() { must git -C "$fix" --git-dir="$fix/.git" --work-tree="$fix" "$@"; }
  commit() { fgit add -A; fgit commit -q --allow-empty -m "${1:-change}"; }
  # fixture: a new repository with one commit on branch base, on branch topic.
  fixture() {
    fixes=$((fixes + 1))
    fix="$top/fix$fixes"
    must mkdir -p "$fix/bazel" "$fix/tools/ci" "$fix/test" "$fix/pagespeed" "$fix/net"
    fgit init -q
    fgit checkout -q -b base
    printf 'module(name = "x")\nnon_bcr = use_extension("//bazel:extensions.bzl", "non_bcr")\n' > "$fix/MODULE.bazel"
    echo '{}' > "$fix/MODULE.bazel.lock"
    printf '# load(":unused.bzl", "u")\nload("//bazel:repos.bzl", "r")\n' > "$fix/bazel/extensions.bzl"
    printf 'load(\n    ":dep.bzl",\n    "d",\n)\n' > "$fix/bazel/repos.bzl"
    echo 'd = 1' > "$fix/bazel/dep.bzl"
    echo 'u = 1' > "$fix/bazel/unused.bzl"
    printf 'int a;\nint b;\n' > "$fix/test/a_test.cc"
    echo 'int a;' > "$fix/pagespeed/a.cc"
    cat > "$fix/.pre-commit-config.yaml" <<'END'
      - id: trailing-whitespace
        exclude: '\.patch$'
      - id: clang-format
        exclude: '^(third_party|skipped|pagespeed/iis)/'
END
    must cp "$REPO/tools/ci/lint-select-scope.sh" "$REPO/tools/ci/lint-format-select.sh" \
      "$REPO/tools/ci/check_release_note.sh" "$fix/tools/ci/"
    commit base
    fgit checkout -q -b topic
  }
  # script TABLE: a copy of this script in the fixture, with TABLE for checks.
  script() {
    T="$1" awk '
      /^CHECKS=\047/ {print "CHECKS=\047"; print ENVIRON["T"]; skip = 1; next}
      skip && /^\047/ {skip = 0}
      !skip' "$SELF" > "$fix/tools/preflight.sh"
  }
  # start ARGS: runs that copy the way a person does, with a TMPDIR to inspect.
  start() {
    out="$(TMPDIR="$top/t" "$BASH" "$fix/tools/preflight.sh" --base base "$@" 2>&1)"
    rc=$?
  }
  # What a stray git command would change in the repository $1.
  state() {
    git --git-dir="$1/.git" --work-tree="$1" log --all --format='%H %D'
    cat "$1/.git/config" "$1/.git/HEAD"
    cksum < "$1/.git/index"
    find "$1" -type f | sort
  }
  BASE=base
  must mkdir "$top/t" "$top/bin" "$top/broken"

  fixture
  if [ -n "${PREFLIGHT_SELF_TEST_BRIEF:-}" ]; then
    echo 'd = 2' > "$fix/bazel/dep.bzl"; commit
    run 'lock - check_module_lock'
    check "brief: the change in the fixture is seen" 1 ' bazel/dep\.bzl$'
    return "$bad"
  fi

  # The table: every line runs a script of this repository or a function here.
  # Outside quotes a command holds no "||", ";", "&" or "|": those can hide a FAIL.
  out=""
  untracked=""
  rc=0
  while read -r name needs cmd; do
    [ -n "$name" ] || continue
    if [[ "$cmd" =~ ^check_[a-z_]+$ ]]; then
      declare -F "$cmd" > /dev/null || out="$out$name: no function $cmd"$'\n'
      continue
    fi
    if [[ "$(sed -e "s/'[^']*'//g" -e 's/"[^"]*"//g' <<< "$cmd")" == *[\|\;\&]* ]]; then
      out="$out$name: more than one command: $cmd"$'\n'
    fi
    files=0
    for word in $cmd; do
      case "$word" in
        tools/* | test/*)
          files=$((files + 1))
          [ -e "$REPO/$word" ] || out="$out$name: no $word"$'\n'
          if ! g -C "$REPO" ls-files --error-unmatch -- "$word" > /dev/null 2>&1; then
            untracked="$untracked$name: $word is not tracked"$'\n'
          fi
          ;;
      esac
    done
    [ "$files" -gt 0 ] || out="$out$name: runs no script of this repository: $cmd"$'\n'
  done <<< "$CHECKS"
  say "$([ -n "$out" ] || echo 1)" "table: every check runs one command, and it exists"
  if [ -e "$REPO/.git" ]; then
    out="$untracked"
    say "$([ -n "$out" ] || echo 1)" "table: every script is tracked"
  else
    skip "table: every script is tracked" "no git repository here"
  fi

  # The runner.
  run 'one - true
two - echo fine'
  check "all pass" 0 '^PASS one [0-9]+s$' '^PASS two [0-9]+s$' '^2 passed, 0 failed, 0 not run, 0 with a note$'
  run 'one - sleep 1
two - echo broken here; exit 3
three - true'
  check "a failing check fails the run and shows its output" 1 '^FAIL two [0-9]+s exit status 3$' \
    '^--- two ---$' '^broken here$' '^2 passed, 1 failed, 0 not run, 0 with a note$'
  line="$(sed -nE 's/^[A-Z]+ ([a-z]+) [0-9]+s.*/\1/p' <<< "$out" | tr '\n' ' ')"
  say "$([ "$line" = "one two three " ] && echo 1)" "the lines are in table order"
  run 'one no-such-tool-here true
two - true
three - echo "SKIP: no socat"
four - echo "569 passed, 7 skipped in 3s"'
  check "a missing tool and skipped parts are NOT_RUN" 0 '^NOT_RUN one [0-9]+s missing tool: no-such-tool-here$' \
    '^NOT_RUN three [0-9]+s in part: SKIP: no socat$' '^NOT_RUN four ' \
    '^1 passed, 0 failed, 3 not run \(one, three, four\), 0 with a note$'
  run 'one no-such-tool-here true
two - false'
  check "NOT_RUN does not hide a failure" 1 '^NOT_RUN one ' '^FAIL two '
  run 'one - exit 77
two - echo "NOTE fake" > "$RESULT"'
  check "a command cannot choose its own result" 1 '^FAIL one ' '^PASS two '
  runs=$((runs + 1))
  out="$(WORK="$top/run$runs"; mkdir "$WORK"; run_one() { :; }; run_checks 'one - true')"
  rc=$?
  check "a check that dies without a result fails" 1 '^FAIL one [0-9]+s ended without a result$'
  run "one - echo \"\$TMPDIR\" > $top/tmp1
two - echo \"\$TMPDIR\" > $top/tmp2"
  say "$([[ "$(cat "$top/tmp1")" == "$top/run$runs/"* && "$(cat "$top/tmp1")" != "$(cat "$top/tmp2")" ]] && echo 1)" \
    "each check has its own TMPDIR in the run's directory"
  TIMEOUT=1
  run "one - trap '' TERM; sleep 60 & echo \$! > $top/pid; while :; do sleep 1; done"
  TIMEOUT=600
  check "a check that hangs and ignores TERM fails" 1 '^FAIL one [0-9]+s no result within 1s$'
  say "$(kill -0 "$(cat "$top/pid")" 2> /dev/null || echo 1)" "its processes are ended"

  # The script as a whole: arguments, jobs, signals, what it leaves behind.
  out="$(BASE=no-such-ref; cd "$fix" && main_run 2> /dev/null)"
  rc=$?
  check "a base that does not resolve fails" 1 '^0 passed, 1 failed, 0 not run, 0 with a note$'
  script 'one - mkdir busy && sleep 0.4 && rmdir busy
two - mkdir busy && sleep 0.4 && rmdir busy
three - mkdir busy && sleep 0.4 && rmdir busy'
  start --jobs 1
  check "--jobs 1: checks do not overlap" 0 '^3 passed'
  script 'one - touch 1; for i in $(seq 100); do [ -f 2 ] && exit 0; sleep 0.1; done; exit 1
two - touch 2; for i in $(seq 100); do [ -f 1 ] && exit 0; sleep 0.1; done; exit 1'
  start --jobs 2
  check "--jobs 2: checks overlap" 0 '^2 passed'
  say "$([ -z "$(ls -A "$top/t")" ] && echo 1)" "a run leaves nothing in TMPDIR"
  for line in "--jobs 0" "--jobs x" "--jobs" "--nonsense"; do
    # shellcheck disable=SC2086  # the words of the arguments
    out="$("$BASH" "$fix/tools/preflight.sh" $line 2> "$top/err")"
    rc=$?
    name=""
    if [ "$rc" -eq 2 ] && [ -z "$out" ] && grep -q -- '--jobs N' "$top/err"; then name=1; fi
    out="$out$(cat "$top/err")"
    say "$name" "arguments '$line': exit 2, the usage on stderr, no verdict"
  done
  script "one - sleep 60 & echo \$! > $top/pid; wait"
  # A background process starts with INT ignored; Python can undo that.
  for sig in TERM:143 HUP:129 INT:130; do
    both="${sig%:*} ends the checks, removes the directory and prints the verdict"
    launch=(env)
    if [ "$sig" = INT:130 ]; then
      if [ -n "$(missing_tool python3)" ]; then skip "$both" "no python3"; continue; fi
      launch=(python3 -c 'import os, signal, sys
signal.signal(signal.SIGINT, signal.SIG_DFL)
os.execvp(sys.argv[1], sys.argv[1:])')
    fi
    : > "$top/pid"
    TMPDIR="$top/t" "${launch[@]}" "$BASH" "$fix/tools/preflight.sh" --base base > "$top/signal" 2>&1 &
    line=$!
    for _ in $(seq 100); do [ -s "$top/pid" ] && break; sleep 0.1; done
    kill "-${sig%:*}" "$line"
    wait "$line"
    rc=$?
    out="$(cat "$top/signal")"
    name=""
    if [ "$rc" -eq "${sig#*:}" ] && [ -s "$top/pid" ] && ! kill -0 "$(cat "$top/pid")" 2> /dev/null \
        && [ -z "$(ls -A "$top/t")" ] && grep -q "stopped by ${sig%:*}" "$top/signal" \
        && [ "$(tail -n 1 "$top/signal")" = "PREFLIGHT fail" ]; then name=1; fi
    say "$name" "$both"
  done

  # Git's environment, as a hook in a linked worktree exports it.
  fixture
  before="$(state "$fix")"
  out="$(GIT_DIR="$fix/.git" GIT_WORK_TREE="$fix" GIT_INDEX_FILE="$fix/.git/index" \
    PREFLIGHT_SELF_TEST_BRIEF=1 "$BASH" "$SELF" --self-test 2>&1)"
  rc=$?
  say "$([ "$rc" -eq 0 ] && [ "$before" = "$(state "$fix")" ] && echo 1)" \
    "an exported GIT_DIR is not followed, and its repository stays as it was"

  # Touched but not changed: a refresh of the index would be a write.
  fixture
  echo 'int c;' >> "$fix/pagespeed/a.cc"; commit
  touch -t 200001010000 "$fix/MODULE.bazel" "$fix/pagespeed/a.cc"
  before="$(cksum < "$fix/.git/index")"
  run 'uncommitted - check_uncommitted
whitespace - check_whitespace
lock - check_module_lock
pins - check_pinned_counts
release - check_release_note'
  say "$([ "$before" = "$(cksum < "$fix/.git/index")" ] && echo 1)" "a run does not write the index"

  # The table itself on a copy of this tree, only without the slow framework
  # tests. Ignored files count: a report or a cache in the tree is a write too.
  fixture
  if [ -e "$REPO/.git" ]; then
    must g -C "$REPO" archive -o "$top/tree.tar" HEAD
  else
    must tar -cf "$top/tree.tar" -C "$REPO" .
  fi
  must tar -xf "$top/tree.tar" -C "$fix"
  fgit add -A -f 2> /dev/null; commit; fgit branch -f base
  before="$(fgit status --porcelain --ignored)"
  run "$(grep -v '^framework-tests ' <<< "$CHECKS")"
  line="$(fgit status --porcelain --ignored)"
  out="$out"$'\n'"$line"
  name="the table leaves the tree as it was, ignored files included"
  if [ -n "$(missing_tool python3)" ]; then
    skip "$name" "no python3"
  else
    say "$([ "$rc" -eq 0 ] && [ "$before" = "$line" ] && echo 1)" "$name"
  fi

  # A git that finds the base, as the runner needs, and nothing more.
  broken="$top/broken"
  printf '#!/bin/sh\nfor a; do case "$a" in merge-base | rev-parse) exec "%s" "$@" ;; esac; done\nexit 128\n' \
    "$real_git" > "$broken/git"
  chmod +x "$broken/git"
  line="$PATH"
  PATH="$broken:$PATH"
  run 'uncommitted - check_uncommitted
whitespace - check_whitespace
release - check_release_note
lock - check_module_lock
pins - check_pinned_counts
format - check_clang_format
other - check_clang_format_other
console - check_console_page
arch - check_arch_paths
script git true'
  PATH="$line"
  check "no check passes when git fails" 1 '^FAIL script [0-9]+s git fails here$' \
    '^0 passed, 10 failed, 0 not run, 0 with a note$'

  # The lock.
  fixture
  run 'lock - check_module_lock'
  check "lock: nothing changed" 0 '^PASS lock '
  echo '# a comment' >> "$fix/MODULE.bazel"; commit
  run 'lock - check_module_lock'
  check "lock: a comment in MODULE.bazel" 0 '^PASS lock '
  echo 'u = 2' > "$fix/bazel/unused.bzl"; commit
  run 'lock - check_module_lock'
  check "lock: a .bzl file no extension loads" 0 '^PASS lock '
  echo 'X = "bazel_dep(1)"' >> "$fix/MODULE.bazel"; commit
  run 'lock - check_module_lock'
  check "lock: a line of MODULE.bazel that is no dependency" 0 '^NOTE lock '
  for line in 'bazel_dep(name = "y", version = "1")' 'archive_override(\n    module_name = "y",\n)' \
      'non_bcr.tag(name = "y")' 'use_repo(\n    non_bcr,\n    "y",\n)'; do
    fixture
    printf '%b\n' "$line" >> "$fix/MODULE.bazel"; commit
    run 'lock - check_module_lock'
    check "lock: ${line%%(*} alone" 1 '^FAIL lock ' '^Changed without MODULE.bazel.lock: MODULE.bazel$' 'runs no Bazel'
  done
  fgit branch -f base
  sed 's/"y"/"yy"/' "$fix/MODULE.bazel" > "$top/m"
  must cp "$top/m" "$fix/MODULE.bazel"; commit
  run 'lock - check_module_lock'
  check "lock: a line inside a use_repo statement" 1 '^FAIL lock ' 'lock: MODULE.bazel$'
  echo '{"y": 1}' > "$fix/MODULE.bazel.lock"; commit
  run 'lock - check_module_lock'
  check "lock: MODULE.bazel with the lock" 0 '^PASS lock [0-9]+s .*only CI'
  fixture
  echo 'd = 2' > "$fix/bazel/dep.bzl"; commit
  run 'lock - check_module_lock'
  check "lock: a loaded .bzl file alone" 1 '^FAIL lock ' ' bazel/dep\.bzl$'
  fixture
  fgit mv bazel/extensions.bzl bazel/moved.bzl; commit
  run 'lock - check_module_lock'
  check "lock: an extension file that is not there" 1 '^FAIL lock ' 'bazel/extensions\.bzl .*does not exist'

  for line in '.bazelversion:9.9.9' '.bazelrc:common --registry=https://example.com'; do
    fixture
    echo "${line#*:}" > "$fix/${line%%:*}"; commit
    run 'lock - check_module_lock'
    check "lock: ${line%%:*} alone" 0 '^NOTE lock [0-9]+s the Bazel version or a registry' "lock: ${line%%:*}\$"
  done
  echo 'build --jobs=4' >> "$fix/.bazelrc"; commit; fgit branch -f base HEAD~1
  run 'lock - check_module_lock'
  check "lock: another line of .bazelrc" 0 '^PASS lock [0-9]+s compared: '

  # Whitespace.
  fixture
  printf 'one\r\ntwo\r\n\n' > "$fix/crlf.md"; commit
  run 'ws - check_whitespace'
  check "whitespace: CRLF line ends and a blank last line" 0 '^PASS ws '
  echo 'trailing ' > "$fix/x.patch"; commit
  run 'ws - check_whitespace'
  check "whitespace: a file the commit hook exempts" 0 '^NOTE ws ' '^x\.patch:1: trailing whitespace'
  printf '%s HEAD\n' '<<<<<<<' > "$fix/x.patch"; commit
  run 'ws - check_whitespace'
  check "whitespace: a conflict marker, even there" 1 'leftover conflict marker'
  fixture
  echo 'trailing ' > "$fix/é b.txt"; commit
  run 'ws - check_whitespace'
  check "whitespace: trailing blanks" 1 '^é b\.txt:1: trailing whitespace'

  # Uncommitted edits.
  fixture
  run 'dirty - check_uncommitted'
  check "uncommitted: a clean tree" 0 '^PASS dirty '
  echo x > "$fix/new"
  run 'dirty - check_uncommitted'
  check "uncommitted: a new file" 0 '^NOTE dirty ' 'new$'

  # The release note gate, with the real script.
  fixture
  echo 'int z;' > "$fix/pagespeed/z.cc"; commit
  run 'note - check_release_note'
  check "release note: product code without one" 1 '^FAIL note '
  must mkdir "$fix/changelog.d"
  echo '- One.' > "$fix/changelog.d/one-slug.fixed.md"; commit
  run 'note - check_release_note'
  check "release note: one fragment" 0 '^PASS note '
  echo '- Two.' > "$fix/changelog.d/two-slug.added.md"; commit
  run 'note - check_release_note'
  check "release note: fragments of two slugs" 1 '^FAIL note ' 'more than one slug'

  # clang-format, with a stand-in that rejects BAD in the lines it is given.
  fixture
  cat > "$top/bin/cf" <<'END'
#!/bin/bash
ranges="" files=()
for a; do
  case "$a" in
    --lines=*) ranges="$ranges ${a#--lines=}" ;;
    -*) ;;
    *) files+=("$a") ;;
  esac
done
for f in "${files[@]}"; do
  for r in ${ranges:-1:9}; do
    sed -n "${r%:*},${r#*:}p" "$f" | grep BAD && { echo "$f: error: [-Wclang-format-violations]"; exit 1; }
  done
done
exit 0
END
  printf '#!/bin/sh\necho "format.sh: using %s (20.1.8); scope=changed mode=check" >&2\n' "$top/bin/cf" > "$fix/tools/format.sh"
  chmod +x "$top/bin/cf" "$fix/tools/format.sh"
  printf 'int a; // BAD\nint b;\n' > "$fix/test/a_test.cc"
  commit; fgit branch -f base
  both='fmt - check_clang_format
other - check_clang_format_other'
  run "$both"
  check "clang-format: nothing changed" 0 '^PASS fmt [0-9]+s no changed' '^PASS other [0-9]+s no other'
  printf 'int a; // BAD\nint c;\n' > "$fix/test/a_test.cc"
  must mkdir -p "$fix/skipped" "$fix/test/pagespeed/iis" "$fix/test/system/iis/x" "$fix/pagespeed/iis"
  for line in skipped/s.h test/pagespeed/iis/i.cc test/system/iis/x/i.cc pagespeed/iis/i.cc; do echo 'BAD' > "$fix/$line"; done
  printf '// DO NOT EDIT BY HAND\nBAD\n' > "$fix/pagespeed/generated.cc"
  commit
  run "$both"
  check "clang-format: untouched lines and excluded files" 0 '^PASS fmt ' '^PASS other [0-9]+s 1 file'
  printf 'int a; // BAD\nint c; // BAD\n' > "$fix/test/a_test.cc"
  printf 'BAD\nBAD\nBAD\n' > "$fix/test/é b.cc"; commit
  run "$both"
  check "clang-format: files CI does not check are a NOTE with the fix" 0 '^PASS fmt ' '^NOTE other [0-9]+s 2 file' \
    '^To fix: .*/cf -i --lines=2:2 test/a_test\.cc$' '^To fix: .*/cf -i --lines=1:3 .*b\.cc'
  echo 'BAD' > "$fix/pagespeed/a.cc"; commit
  run "$both"
  check "clang-format: a file CI checks fails" 1 '^FAIL fmt ' '^pagespeed/a\.cc: error'
  printf '#!/bin/sh\necho "ERROR: no clang-format" >&2\nexit 1\n' > "$fix/tools/format.sh"
  run "$both"
  check "clang-format: no formatter" 0 '^NOT_RUN fmt ' '^NOT_RUN other '

  # clang-tidy cannot be judged without a build; no check may claim it.
  out="$(list_checks | grep -i tidy)"
  rc=0
  line="$(usage | grep -c 'clang-tidy')"
  say "$([ -z "$out" ] && [ "$line" -gt 0 ] && echo 1)" "clang-tidy: no check claims it, and the usage says so"

  # Pinned counts.
  fixture
  must mkdir -p "$fix/lib" "$fix/pagespeed/system/console/src" "$fix/test/net/instaweb/rewriter" "$fix/net/instaweb/rewriter"
  printf 'one\n' > "$fix/lib/ro ws.txt"
  echo 'ROWS = 1' > "$fix/test/rows_test.py"
  echo 'export const LIST = [1];' > "$fix/pagespeed/system/console/src/é b.ts"
  echo 'expect(LIST_A).toHaveLength(1);' > "$fix/pagespeed/system/console/src/é b.test.ts"
  echo 'Emit("style");' > "$fix/net/instaweb/rewriter/w.cc"
  echo 'EXPECT_EQ(1, CountsOf("Emit(", w));' > "$fix/test/net/instaweb/rewriter/inline_style_writers_lint.cc"
  commit; fgit branch -f base
  PINS='^lib/ro ws\.txt$~~test/rows_test.py~^ROWS ='
  run 'pins - check_pinned_counts'
  check "pins: nothing changed" 0 '^PASS pins '
  echo two >> "$fix/lib/ro ws.txt"; commit
  run 'pins - check_pinned_counts'
  check "pins: the rows changed and the pin did not" 0 '^NOTE pins ' '^  test/rows_test\.py:1:ROWS = 1$' '1 with a note$'
  echo 'ROWS = 2' > "$fix/test/rows_test.py"; commit
  run 'pins - check_pinned_counts'
  check "pins: both changed" 0 '^PASS pins '
  echo 'export const LIST = [1, 2];' > "$fix/pagespeed/system/console/src/é b.ts"
  echo 'Emit("more");' >> "$fix/net/instaweb/rewriter/w.cc"; commit
  run 'pins - check_pinned_counts'
  check "pins: a console list and a counted text" 0 '^NOTE pins [0-9]+s 2 pin' 'é b\.test\.ts:1:' 'inline_style_writers_lint\.cc:1:'
  PINS='^lib/ro ws\.txt$~~test/rows_test.py~^NO_SUCH_PIN
^lib/gone\.txt$~~test/rows_test.py~^ROWS ='
  run 'pins - check_pinned_counts'
  check "pins: stale table rows are said" 0 '^NOTE pins ' 'out of date.*NO_SUCH_PIN' 'out of date.*lib/gone'
  fgit rm -rq pagespeed/system test/net; commit
  run 'pins - check_pinned_counts'
  check "pins: a list or test that moved is said" 0 '^NOTE pins ' 'out of date.*console test' 'out of date.*CountsOf'

  # The other functions here.
  fixture
  must mkdir -p "$fix/pagespeed/system/console"
  echo true > "$fix/pagespeed/system/console/check-bundle-stamp.sh"
  echo page > "$fix/pagespeed/system/console/admin_console.html"
  must cp "$REPO/tools/ci/check_arch_paths.sh" "$fix/tools/ci/"
  commit
  run 'console - check_console_page
arch - check_arch_paths'
  check "console page: a change is a NOTE; arch paths: an empty list fails" 1 '^NOTE console ' '^FAIL arch '
  echo false > "$fix/pagespeed/system/console/check-bundle-stamp.sh"
  echo 'exit 1' > "$fix/tools/assert-repo-signing-key.sh"
  echo 'raise SystemExit(1)' > "$fix/tools/ci/check_optimizer_pin_pair.py"
  run 'console - check_console_page
key - check_signing_key
pin - check_pin_checker'
  check "console page, signing key, pin checker: a failing script fails" 1 '^FAIL console ' '^FAIL key ' '^FAIL pin '

  echo
  if [ "$bad" -ne 0 ]; then echo "preflight self-test: $bad of $cases cases FAILED"; return 1; fi
  line=""
  [ "$skipped" -eq 0 ] || line=", $skipped not run"
  echo "preflight self-test: all $cases cases pass$line"
}

main_run() {
  resolve_base || return 1
  run_checks "$CHECKS"
}

usage() { sed -n '/^# Preflight:/,/^# PREFLIGHT_TIMEOUT/p' "$SELF" | sed 's/^# \{0,1\}//'; }

bad_arguments() {
  echo "preflight: $1" >&2
  usage >&2
  exit 2
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --base | --jobs)
      [ "$#" -ge 2 ] || bad_arguments "$1 needs a value"
      if [ "$1" = --base ]; then BASE="$2"; else JOBS="$2"; fi
      shift 2
      ;;
    --list) MODE=list; shift ;;
    --self-test) MODE=self-test; shift ;;
    -h | --help) usage; exit 0 ;;
    *) bad_arguments "unknown argument: $1" ;;
  esac
done
[[ "$JOBS" =~ ^[1-9][0-9]*$ ]] || bad_arguments "--jobs needs a number above 0"
[[ "$TIMEOUT" =~ ^[1-9][0-9]*$ ]] || bad_arguments "PREFLIGHT_TIMEOUT needs a number above 0"

if [ "$MODE" = list ]; then list_checks; exit 0; fi

cd "$REPO" || exit 1
trap cleanup EXIT
trap 'on_signal INT 130' INT
trap 'on_signal TERM 143' TERM
trap 'on_signal HUP 129' HUP
if ! WORK="$(mktemp -d "${TMPDIR:-/tmp}/preflight.XXXXXX")"; then
  cannot_run
  exit 1
fi
if [ "$MODE" = self-test ]; then self_test; else main_run; fi
exit
