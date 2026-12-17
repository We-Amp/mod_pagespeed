#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for the issue-body size cap in tools/sbom/post-findings-issue.sh: a fake
# `gh` on PATH logs every call and keeps each --body it is given. The findings
# files are generated here. No network, no token.
#
# Run: tools/ci/test_post_findings_issue.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT="${HERE}/../sbom/post-findings-issue.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

BIN="${WORK}/bin"
mkdir -p "${BIN}"
# Fake gh. `issue list` prints FAKE_EXISTING (empty: no open issue). Every
# call is logged to FAKE_LOG as `<subcommand> <verb>`; the --body of an
# issue create or edit is written to FAKE_DIR/body.<n>, n counting up.
cat > "${BIN}/gh" <<'GH'
#!/usr/bin/env bash
echo "$1 $2" >> "${FAKE_LOG}"
case "$1 $2" in
  "issue list") [ -n "${FAKE_EXISTING:-}" ] && echo "${FAKE_EXISTING}" ;;
  "issue create"|"issue edit")
    n=$(($(find "${FAKE_DIR}" -name 'body.*' | wc -l) + 1))
    while [ $# -gt 0 ]; do
      [ "$1" = --body ] && printf '%s' "$2" > "${FAKE_DIR}/body.${n}"
      shift
    done ;;
esac
exit 0
GH
chmod +x "${BIN}/gh"

fails=0
check() {
  if [ "$2" = "$3" ]; then
    echo "ok: $1"
  else
    echo "FAIL: $1: expected [$2], got [$3]" >&2
    fails=$((fails + 1))
  fi
}
# UTF-16 code units of a file: never fewer than the characters GitHub counts.
units() { python3 -I -c 'import sys; print(len(open(sys.argv[1], encoding="utf-8").read().encode("utf-16-le")) // 2)' "$1"; }
bytes() { wc -c < "$1" | tr -d ' '; }
calls() { grep -c "^issue $1\$" "${FAKE_LOG}" || true; }
# fits <file>: within the limit (LIM, default 60000) in bytes and in UTF-16
# units.
fits() {
  if [ "$(bytes "$1")" -le "${LIM:-60000}" ] && [ "$(units "$1")" -le "${LIM:-60000}" ]; then echo yes; else echo no; fi
}
has() { if grep -qF -- "$2" "$1"; then echo yes; else echo no; fi; }
# post <findings file> [existing issue number]: one run of the script, fresh
# log and bodies.
post() {
  rm -rf "${WORK}/case"
  mkdir -p "${WORK}/case"
  : > "${WORK}/case/log"
  FAKE_DIR="${WORK}/case" FAKE_LOG="${WORK}/case/log" FAKE_EXISTING="${2:-}" \
    GITHUB_REPOSITORY=o/r GITHUB_SERVER_URL=https://github.example GITHUB_RUN_ID=4242 \
    FINDINGS_ARTIFACT=nightly-dep-scan-findings LOOKUP_RETRY_SLEEP=0 FINDINGS_BODY_LIMIT="${LIM:-60000}" \
    PATH="${BIN}:${PATH}" bash "${SCRIPT}" L T "$1" 2> "${WORK}/case/stderr"
}
FAKE_LOG="${WORK}/case/log"
BODY="${WORK}/case/body.1"
RUN="https://github.example/o/r/actions/runs/4242"
unset DRY_RUN FINDINGS_BODY_LIMIT LIM

# A scan report over the limit: four sections, 1200 findings, every 100th
# with a fix, the last section's first fix line being the only one in it.
big="${WORK}/big.md"
for s in 1 2 3 4; do
  echo "### \`image-${s}\`: 300 medium+ finding(s)"
  for i in $(seq 1 300); do
    if [ $((i % 100)) -eq 0 ]; then
      echo "- **pkg${s}-${i}@1.0.${i}**: High [CVE-2026-${s}${i}] fix: 1.0.$((i + 1))"
    else
      echo "- **pkg${s}-${i}@1.0.${i}**: Medium ✅ padding [CVE-2026-${s}${i}] fix: none"
    fi
  done
  echo
done > "${big}"

post "${big}"
check "oversize: one create" "1" "$(calls create)"
check "oversize: no edit" "0" "$(calls edit)"
check "oversize: the body fits" "yes" "$(fits "${BODY}")"
check "oversize: the run link" "yes" "$(has "${BODY}" "[workflow run](${RUN})")"
check "oversize: the artifact name" "yes" "$(has "${BODY}" 'artifact `nightly-dep-scan-findings`')"
check "oversize: the omitted-lines marker" "yes" "$(has "${BODY}" 'more lines omitted')"
check "oversize: the totals" "yes" "$(has "${BODY}" '1208 lines, 1200 findings')"
check "oversize: the automation footer" "yes" "$(has "${BODY}" '_Automated by')"
check "oversize: every section heading in the summary" "4" "$(grep -c '^- `image-[1-4]`: 300 medium+ finding(s)$' "${BODY}")"
check "oversize: every fix-available line kept" "12" "$(grep -c 'fix: 1\.0\.' "${BODY}")"
first_fix_none="$(grep -n 'fix: none' "${BODY}" | sed -n 1p | cut -d: -f1)"
last_fix="$(grep -n 'fix: 1\.0\.' "${BODY}" | sed -n '$p' | cut -d: -f1)"
check "oversize: fix-available lines come first" "yes" "$([ "${last_fix}" -lt "${first_fix_none}" ] && echo yes || echo no)"
kept="$(grep -c '^- \*\*pkg' "${BODY}")"
omitted="$(sed -n 's/^_… \([0-9][0-9]*\) more lines omitted.*/\1/p' "${BODY}")"
check "oversize: shown + omitted = all findings" "1200" "$((kept + omitted))"
check "oversize: every kept line is a whole input line" "0" \
  "$(grep '^- \*\*pkg' "${BODY}" | grep -cvxFf "${big}" || true)"
check "oversize: the group labels are bold lines" "2" \
  "$(grep -cxE '\*\*(Findings with a fix available|The rest):\*\*' "${BODY}")"
check "oversize: the section lines kept verbatim, no other heading level" "0" \
  "$(grep -E '^#' "${BODY}" | grep -cvxFf "${big}" || true)"
first="$(sed '/^_Automated by/d' "${BODY}")"

# The same report with LC_ALL=C: the same shortened body.
LC_ALL=C post "${big}"
check "LC_ALL=C: the same shortened body" "yes" "$([ "$(sed '/^_Automated by/d' "${BODY}")" = "${first}" ] && echo yes || echo no)"

# The same oversize report again, with the issue open: one edit of that
# issue, no second issue, and the same body apart from the run timestamp.
post "${big}" 7
check "rerun: no create" "0" "$(calls create)"
check "rerun: one edit" "1" "$(calls edit)"
check "rerun: the same shortened body" "yes" "$([ "$(sed '/^_Automated by/d' "${BODY}")" = "${first}" ] && echo yes || echo no)"

# A report under the limit is posted unchanged: the file, then the footer.
small="${WORK}/small.md"
head -40 "${big}" > "${small}"
post "${small}"
check "small: one create" "1" "$(calls create)"
size="$(wc -c < "${small}" | tr -d ' ')"
check "small: the findings byte-identical" "yes" \
  "$(head -c "$((size - 1))" "${BODY}" | cmp -s - <(head -c "$((size - 1))" "${small}") && echo yes || echo no)"
rest="$(tail -c +"${size}" "${BODY}")"
nl=$'\n'
check "small: then only the footer" "yes" \
  "$([[ "${rest}" == "${nl}${nl}---${nl}_Automated by"* ]] && echo yes || echo no)"
check "small: nothing omitted" "no" "$(has "${BODY}" 'more lines omitted')"

# Exactly at the limit the body is posted unchanged; one byte over, it is
# shortened. The small case above gives the posted size.
LIM="$(bytes "${BODY}")"
post "${small}"
check "at the limit: unchanged" "no" "$(has "${BODY}" 'more lines omitted')"
check "at the limit: the size" "${LIM}" "$(bytes "${BODY}")"
LIM=$((LIM - 1))
post "${small}"
check "one byte over the limit: shortened" "yes" "$(has "${BODY}" 'more lines omitted')"
check "one byte over the limit: fits" "yes" "$(fits "${BODY}")"
unset LIM

# Multibyte text under the limit in bytes is posted unchanged: 15,000
# three-byte check marks.
wide="${WORK}/wide.md"
for _ in $(seq 1 150); do printf '✅%.0s' $(seq 1 100); echo; done > "${wide}"
post "${wide}"
check "multibyte under the limit: unchanged" "no" "$(has "${BODY}" 'more lines omitted')"
check "multibyte: all lines posted" "150" "$(grep -c '^✅' "${BODY}")"

# Bytes, not characters: 16,000 four-byte characters are 16,000 characters
# but 32,000 UTF-16 units and 64,000 bytes, so the body is shortened, and the
# result fits in bytes and in UTF-16 units.
astral="${WORK}/astral.md"
for _ in $(seq 1 160); do printf '\360\237\230\200%.0s' $(seq 1 100); echo; done > "${astral}"
post "${astral}"
check "astral over the limit in bytes: shortened" "yes" "$(has "${BODY}" 'more lines omitted')"
check "astral: the body fits" "yes" "$(fits "${BODY}")"

# Scan format: only a real `fix: <value>` other than none counts as a fix.
# `prefix:`, `fix: None`, `fix: NONE` and an empty `fix:` do not.
odd="${WORK}/odd.md"
{
  echo "### \`image-x\`: 1003 medium+ finding(s)"
  echo "- **a@1**: Medium [CVE-A] prefix: 2.0 fix: none"
  echo "- **b@1**: Medium [CVE-B] fix: None"
  echo "- **c@1**: Medium [CVE-C] fix: NONE"
  echo "- **d@1**: Medium [CVE-D] fix: "
  for i in $(seq 1 1000); do echo "- **pad${i}@1**: Medium padding padding padding padding [CVE-P${i}] fix: none"; done
  echo "- **z@1**: High [CVE-Z] fix: 2.0"
} > "${odd}"
post "${odd}"
check "odd: shortened" "yes" "$(has "${BODY}" 'more lines omitted')"
fixgroup="$(sed -n '/^\*\*Findings with a fix available:\*\*$/,/^\*\*The rest:\*\*$/p' "${BODY}" | grep '^- ' || true)"
check "odd: only the real fix in the fix group" "- **z@1**: High [CVE-Z] fix: 2.0" "${fixgroup}"
check "odd: the others are in the rest" "4" "$(grep -cE '^- \*\*[a-d]@1\*\*' "${BODY}")"

# Markdown in another shape: plain truncation in order, at a whole line,
# with the marker and the link; a state-marker comment survives.
prose="${WORK}/prose.md"
{
  echo "Some report"
  for i in $(seq 1 2000); do echo "line ${i} of an unstructured report, padded to be long enough"; done
  echo "<!-- clean-nights: 0 -->"
} > "${prose}"
post "${prose}"
check "prose: one create" "1" "$(calls create)"
check "prose: the body fits" "yes" "$(fits "${BODY}")"
check "prose: plain truncation" "yes" "$(has "${BODY}" 'Below: the first lines')"
check "prose: a finding count of 0" "yes" "$(has "${BODY}" '(2002 lines, 0 findings, ')"
check "prose: the run link" "yes" "$(has "${BODY}" "[workflow run](${RUN})")"
check "prose: the omitted-lines marker" "yes" "$(has "${BODY}" 'more lines omitted')"
check "prose: the state marker kept" "1" "$(grep -c '^<!-- clean-nights: 0 -->$' "${BODY}")"
kept="$(grep -c '^line [0-9]* of an' "${BODY}")"
check "prose: the kept lines are the first ones, in order" "yes" \
  "$([ "$(grep '^line [0-9]* of an' "${BODY}")" = "$(sed -n "2,$((kept + 1))p" "${prose}")" ] && echo yes || echo no)"
omitted="$(sed -n 's/^_… \([0-9][0-9]*\) more lines omitted.*/\1/p' "${BODY}")"
check "prose: shown + omitted = all lines" "2001" "$((kept + 1 + omitted))"

if [ "${fails}" -eq 0 ]; then
  echo "test_post_findings_issue: all checks passed"
  exit 0
fi
echo "test_post_findings_issue: ${fails} check(s) FAILED" >&2
exit 1
