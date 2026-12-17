#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Surface report-only dependency-scan findings as a single, idempotent GitHub
# issue. Meant to run ONLY on scheduled / manual cron runs —
# the per-PR gates are elsewhere; this turns the otherwise-invisible daily
# report into an actionable, tracked signal.
#
#   post-findings-issue.sh <label> <title> <findings-md-file> [resolve-hint]
#
# Behavior (find-or-create, one open issue per <label>):
#   - findings present  → create the issue (or update its body) with the
#                         findings + a timestamp; the issue's OPEN state means
#                         "unresolved findings exist".
#   - findings empty    → comment "clean" on and CLOSE any existing open issue.
# Idempotent: never opens a second issue, never spams when nothing changed body.
#
# Needs `gh` + GH_TOKEN with `issues: write`. Set DRY_RUN=1 to echo, not act.
# Optional knobs (defaults keep the original dep-scan wording):
#   [resolve-hint] 4th arg — trailer telling the reader how to resolve.
#   LABEL_DESC  env — description used when the marker label is created.
#   CLEAN_NOTE  env — phrase used in the auto-close comment.
#   FINDINGS_ARTIFACT env — name of the run artifact that holds the complete
#               findings; named in the body when the findings are shortened.
#   FINDINGS_BODY_LIMIT env — most bytes the issue body may have (default
#               60000; GitHub refuses a body over 65536 characters).
# A body over FINDINGS_BODY_LIMIT bytes is shortened, never refused: see
# shorten_body below. Bytes are never fewer than characters or UTF-16 units,
# so the byte limit holds however GitHub counts, in any locale. The footer
# (timestamp, run link, hint) counts against the limit. The shortened text
# depends on the findings file, the run link and FINDINGS_ARTIFACT only, so
# an unchanged oversize report posts the same text apart from the run link
# and the footer.
set -uo pipefail

LABEL="${1:?label}"; TITLE="${2:?title}"; BODY_FILE="${3:?findings md file}"
HINT="${4:-Fix the dep or record a justified suppression (\`sbom/*.vex.json\` / \`cve-ignore.yaml\`); this issue auto-closes when the scan is clean.}"
REPO="${GITHUB_REPOSITORY:?GITHUB_REPOSITORY unset}"
RUN_URL="${GITHUB_SERVER_URL:-https://github.com}/${REPO}/actions/runs/${GITHUB_RUN_ID:-}"
NOW="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
LIMIT="${FINDINGS_BODY_LIMIT:-60000}"

gh_() { if [ "${DRY_RUN:-0}" = "1" ]; then echo "DRY: gh $*" >&2; else gh "$@"; fi; }

# nbytes <text>: its length in bytes.
nbytes() { printf '%s' "$1" | LC_ALL=C wc -c | tr -d ' '; }

# shorten_body <file> <budget> <bytes>: a body of at most <budget> bytes that
# stands in for the findings in <file> (<bytes> bytes in full, with the
# footer). It opens with a note that the list
# was shortened, its size, and where the complete findings are (the run, and
# the artifact when FINDINGS_ARTIFACT names one), and ends with a
# "… N more lines omitted" line. Whole-line HTML comments (state markers such
# as `<!-- clean-nights: N -->`) are always kept, at the end.
#   - Scan format (`### ` section headings and `- … fix: <ver|none>` lines):
#     every section heading, with its count, as a summary; then the findings
#     with a fix (a `fix: <value>` whose value is not `none`, in any case)
#     under their headings; then the rest; cut at a whole line once the
#     budget is spent. The cut is final: the first line that does not fit
#     ends the list, even when a shorter line after it would fit.
#   - Any other markdown: the lines in order, cut at a whole line.
shorten_body() {
  SB_BUDGET="$2" SB_BYTES="$3" SB_RUN="$RUN_URL" SB_ART="${FINDINGS_ARTIFACT:-}" \
    LC_ALL=C awk '
    function emit(s) {
      if (full || used + length(s) + 1 > cap) { full = 1; return 0 }
      out = out s "\n"; used += length(s) + 1; return 1
    }
    function marker(s) { return s ~ /^[[:space:]]*<!--.*-->[[:space:]]*$/ }
    function fixval(s) {
      if (s !~ /^- / || !match(s, /(^|[^[:alnum:]])fix: [^[:space:]]+/)) return ""
      s = substr(s, RSTART, RLENGTH)
      sub(/.*fix: /, "", s)
      return s
    }
    function fixline(s,   v) {
      v = fixval(s)
      return v != "" && tolower(v) !~ /^none([^[:alnum:]]|$)/
    }
    { L[++n] = $0 }
    END {
      where = "[workflow run](" ENVIRON["SB_RUN"] ")"
      if (ENVIRON["SB_ART"] != "") where = where ", artifact `" ENVIRON["SB_ART"] "`"
      for (i = 1; i <= n; i++) {
        if (marker(L[i])) { marks = marks "\n" L[i]; continue }
        total++
        if (L[i] ~ /^### /) heads++
        else if (L[i] ~ /^- /) { items++; if (fixval(L[i]) != "") scan++ }
        else if (L[i] !~ /[^[:space:]]/) blanks++
      }
      fmt = (heads > 0 && scan > 0)
      tail = "\n_… " n " more lines omitted. The complete findings: " where "._"
      cap = ENVIRON["SB_BUDGET"] - length(tail) - length(marks) - 1
      emit("> **The complete findings did not fit in one issue body** (" n " lines, " \
        (items + 0) " findings, " ENVIRON["SB_BYTES"] " bytes). " \
        (fmt ? "Below: every section with its count, then the findings with a fix available, then the rest" \
             : "Below: the first lines") \
        ", cut at a whole line. The complete findings: " where ".")
      emit("")
      if (fmt) {
        total -= heads + blanks
        emit("**Sections:**")
        for (i = 1; i <= n; i++) if (L[i] ~ /^### /) emit("- " substr(L[i], 5))
        for (pass = 1; pass <= 2; pass++) {
          emit("")
          emit(pass == 1 ? "**Findings with a fix available:**" : "**The rest:**")
          h = ""
          for (i = 1; i <= n && !full; i++) {
            if (L[i] ~ /^### /) { h = L[i]; continue }
            if (marker(L[i]) || L[i] !~ /[^[:space:]]/) continue
            if ((pass == 1) != fixline(L[i])) continue
            if (h != "") { if (!emit(h)) break; h = "" }
            if (emit(L[i])) shown++
          }
        }
      } else {
        for (i = 1; i <= n && !full; i++) {
          if (marker(L[i])) continue
          if (emit(L[i])) shown++
        }
      }
      if (total - shown > 0) {
        tail = "\n_… " (total - shown) " more lines omitted. The complete findings: " where "._"
        out = out tail "\n"
      }
      printf "%s%s\n", out, marks
    }' "$1"
}

# Ensure the marker label exists (idempotent); harmless if it already does.
gh_ label create "$LABEL" --repo "$REPO" --color B60205 \
  --description "${LABEL_DESC:-Automated dependency CVE findings}" --force >/dev/null 2>&1 || true

# At most one open tracking issue per label.
existing="$(gh issue list --repo "$REPO" --label "$LABEL" --state open \
  --json number --jq '.[0].number // empty' 2>/dev/null || true)"

has_findings=0
[ -s "$BODY_FILE" ] && grep -q '[^[:space:]]' "$BODY_FILE" && has_findings=1

if [ "$has_findings" = "1" ]; then
  footer="

---
_Automated by \`${GITHUB_WORKFLOW:-dep-scan}\` at ${NOW} — [run](${RUN_URL}). ${HINT}_"
  body="$(cat "$BODY_FILE")${footer}"
  size="$(nbytes "$body")"
  if [ "$size" -gt "$LIMIT" ]; then
    body="$(shorten_body "$BODY_FILE" "$((LIMIT - $(nbytes "$footer")))" "$size")${footer}"
    echo "::notice::the findings body is ${size} bytes, over the ${LIMIT}-byte limit; posting a shortened body ($(nbytes "$body") bytes)" >&2
  fi
  if [ -n "$existing" ]; then
    gh_ issue edit "$existing" --repo "$REPO" --body "$body"
    echo "updated issue #$existing" >&2
  else
    gh_ issue create --repo "$REPO" --title "$TITLE" --label "$LABEL" --body "$body"
    echo "created tracking issue" >&2
  fi
else
  if [ -n "$existing" ]; then
    gh_ issue comment "$existing" --repo "$REPO" --body "✅ ${CLEAN_NOTE:-No medium+ findings} as of ${NOW} ([run](${RUN_URL})). Auto-closing."
    gh_ issue close "$existing" --repo "$REPO"
    echo "closed issue #$existing (clean)" >&2
  else
    echo "clean, no open issue — nothing to do" >&2
  fi
fi
