#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Keep the copies of the agent-serving gap table in step with the module.

The table of what keeps the HTML cache from serving agents, each row with its
fix, has one source: kDaemonHtmlServeGapTable in
pagespeed/system/daemon_html_serve_gaps.cc. Other surfaces carry copies (the
admin console, and pagespeed-doctor, which is a shell script). This reads the
source rows and compares every copy with them, field by field.

  serve_gap_tables.py --check   exit 1 and name each difference

Each copy sits between "BEGIN SERVE GAP TABLE" and "END SERVE GAP TABLE"
marker lines. To add a copy, add an entry to COPIES: its path, a reader that
turns the block into rows, which rows it carries ("module": the rows the
module evaluates; "all": every row) and which fields it carries. A shell copy
can use read_pipe_block: one `code|severity|what|fix` line per row.
"""
import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SOURCE = "pagespeed/system/daemon_html_serve_gaps.cc"
FIELDS = ("code", "severity", "what", "fix")

BEGIN = "BEGIN SERVE GAP TABLE"
END = "END SERVE GAP TABLE"


def block(rel):
    text = (ROOT / rel).read_text(encoding="utf-8")
    start = text.find(BEGIN)
    end = text.find(END)
    if start < 0 or end < start:
        raise SystemExit(f"{rel}: no {BEGIN} ... {END} block")
    return text[start + len(BEGIN):end]


def c_string(literals):
    """The value of adjacent C string literals, as the compiler joins them."""
    out = "".join(re.findall(r'"((?:[^"\\]|\\.)*)"', literals))
    return out.replace('\\"', '"').replace("\\\\", "\\")


def read_source():
    """Every row of the C++ table, with `module` saying whether the module
    evaluates it."""
    rows = []
    body = block(SOURCE)
    for m in re.finditer(r"\{\s*DaemonHtmlServeGap::k\w+\s*,(.*?)\}\s*,", body,
                         re.S):
        # code, severity, module, what, fix: split on the commas between
        # fields, which never sit inside a literal's quotes here.
        parts = re.findall(r'(?:"(?:[^"\\]|\\.)*"\s*)+|k\w+|true|false',
                           m.group(1))
        if len(parts) != 5:
            raise SystemExit(f"{SOURCE}: cannot read row: {m.group(0)!r}")
        code, severity, module, what, fix = parts
        rows.append({
            "code": c_string(code),
            "severity": severity[1:].lower(),
            "module": module == "true",
            "what": c_string(what),
            "fix": c_string(fix),
        })
    if not rows:
        raise SystemExit(f"{SOURCE}: no rows between the markers")
    return rows


def read_ts_block(rel):
    """The console's HTML_CACHE_GAPS: objects of code/severity/what/fix."""
    rows = []
    for obj in re.finditer(r"\{(.*?)\}", block(rel), re.S):
        row = {}
        for key, value in re.findall(r'(\w+):\s*"((?:[^"\\]|\\.)*)"',
                                     obj.group(1)):
            row[key] = value.replace('\\"', '"')
        rows.append(row)
    return rows


def read_pipe_block(rel):
    """One `code|severity|what|fix` line per row, anywhere on the line after
    an optional leading comment or quote (for a shell here-document)."""
    rows = []
    for line in block(rel).splitlines():
        line = line.strip().lstrip("#").strip()
        if line.count("|") != 3:
            continue
        rows.append(dict(zip(FIELDS, (f.strip() for f in line.split("|")))))
    return rows


COPIES = [
    {
        "path": "pagespeed/system/console/src/lib/utils/html-cache.ts",
        "read": read_ts_block,
        "rows": "module",
        "fields": FIELDS,
    },
    {
        "path": "install/common/pagespeed-doctor",
        "read": read_pipe_block,
        "rows": "all",
        "fields": FIELDS,
    },
]


def compare(source, copy):
    want = [r for r in source if copy["rows"] == "all" or r["module"]]
    have = copy["read"](copy["path"])
    problems = []
    want_codes = [r["code"] for r in want]
    have_codes = [r.get("code") for r in have]
    if want_codes != have_codes:
        problems.append(f"{copy['path']}: codes {have_codes} != {want_codes}")
        return problems
    for w, h in zip(want, have):
        for field in copy["fields"]:
            if h.get(field) != w[field]:
                problems.append(
                    f"{copy['path']}: {w['code']}.{field}: "
                    f"{h.get(field)!r} != {w[field]!r}")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", required=True)
    parser.parse_args()
    source = read_source()
    problems = []
    for copy in COPIES:
        problems.extend(compare(source, copy))
    if problems:
        print(f"The copies of {SOURCE} drifted:", file=sys.stderr)
        for p in problems:
            print("  " + p, file=sys.stderr)
        return 1
    print(f"{len(source)} rows; {len(COPIES)} copies in step")
    return 0


if __name__ == "__main__":
    sys.exit(main())
