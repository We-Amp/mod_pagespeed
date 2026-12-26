#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for the report-only mode of tools/sbom/dep-scan.sh: a run without a
# vulnerability database, or in which every scan fails, exits 4 and says so; an
# older database is used, with its date. No network: syft and grype are stand-ins.
#
# Run: tools/ci/test_dep_scan_not_run.sh
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
script="$here/../sbom/dep-scan.sh"
work="$(mktemp -d)"; trap 'rm -rf "$work"' EXIT
fail() { echo "FAIL: $*" >&2; exit 1; }

pin() { sed -n "s/^$1=\"\([^\"]*\)\".*/\1/p" "$script" | head -n1; }
mkdir -p "$work/bin" "$work/none" "$work/old"
echo '{"valid":true,"built":"2026-01-02T03:04:05Z"}' > "$work/old/status"
cat > "$work/bin/syft" <<EOF
#!/bin/sh
[ "\$1" = version ] && { echo "Version: $(pin SYFT_PIN)"; exit 0; }
for a in "\$@"; do case "\$a" in spdx-json=*) echo '{"packages":[1,2]}' > "\${a#spdx-json=}" ;; esac; done
EOF
# LIVE=1: the live database can be fetched. SCAN=fail: every scan fails.
cat > "$work/bin/grype" <<EOF
#!/bin/sh
db="\${GRYPE_DB_CACHE_DIR:-$work/none}"
case "\$1 \$2" in
  "version "*) echo "Version: $(pin GRYPE_PIN)" ;;
  "db update") echo update >> "$work/updates"
    [ "\${LIVE:-}" = 1 ] || exit 1
    echo '{"valid":true,"built":"2026-06-07T08:09:10Z"}' > "\$db/status" ;;
  "db status") cat "\$db/status" 2>/dev/null || { echo '{"valid":false}'; exit 1; } ;;
  *) [ "\${SCAN:-}" != fail ] && [ -f "\$db/status" ] || exit 1
    echo '{"matches":[]}' ;;
esac
EOF
chmod +x "$work/bin/syft" "$work/bin/grype"

scan() { # [NAME=value...] -> $rc, $out; the summary is in $work/out/SUMMARY.md
  rm -rf "$work/none/status" "$work/out" "$work/updates"
  rc=0
  out="$(env -u GRYPE_DB_CACHE_DIR -u GRYPE_DB_AUTO_UPDATE PATH="$work/bin:$PATH" \
    OUT_DIR="$work/out" DEP_SCAN_DB_PAUSES="0 0" "$@" bash "$script" 2>&1)" || rc=$?
}
says() { grep -qF -- "$1" "$work/out/SUMMARY.md" || fail "summary lacks '$1': $(cat "$work/out/SUMMARY.md")"; }

scan LIVE=1
[ "$rc" -eq 0 ] || fail "a scan with the live database must pass, got $rc: $out"
says "database built 2026-06-07T08:09:10Z"
says "| 0 / 0 / 0 / 0 |"

scan
[ "$rc" -eq 4 ] || fail "a scan without a database must exit 4, got $rc: $out"
[ "$(wc -l < "$work/updates" | tr -d ' ')" = 3 ] || fail "want 3 attempts to fetch the database"
says "not run"
grep -q "0 / 0 / 0 / 0" "$work/out/SUMMARY.md" && fail "a scan that did not run reports clean surfaces"

scan DEP_SCAN_FALLBACK_DB_DIR="$work/old"
[ "$rc" -eq 0 ] || fail "a scan with an older database must pass, got $rc: $out"
says "older copy, built 2026-01-02T03:04:05Z"
says "| 0 / 0 / 0 / 0 |"

scan LIVE=1 SCAN=fail
[ "$rc" -eq 4 ] || fail "a run in which every scan fails must exit 4, got $rc: $out"
says "not run"

echo "PASS: a dependency scan that scanned nothing is not a clean one"
