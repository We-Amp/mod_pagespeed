#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The merge of an HTML cache conformance run split into shards.

N shard containers each ran system/test_daemon_html_conformance.py with
PAGESPEED_DHC_SHARD=k/N and wrote shard-<k>-of-<N>.xml (JUnit, stamped by
conftest), shard-<k>.rc (its exit status) and shard-<k>.log into one
directory. This proves that together they ran the whole table exactly once,
each item in the shard the assignment gives it, with the outcomes the lane
allows, and prints the table's summary line once.

Run from test/system:

    python3 -m pagespeed_test_framework.conformance_shard_merge \\
        --port nginx --shards 3 --dir <dir> [--run-id ID --attempt A] [--lane-off]

--run-id and --attempt default to GITHUB_RUN_ID and GITHUB_RUN_ATTEMPT. A shard
may come from an earlier attempt of the run: a rerun of the failed jobs repeats
only the job whose shards were red.
--lane-off says the lane did not provide the daemon_html_conformance fixture
(a hosted runner): then every item must be skipped for exactly that reason;
without it, that skip fails the merge like any other.

Exit status: 0 when every check holds, 1 when one does not, 2 on a usage
error (a missing, empty or out-of-range argument).
"""

import argparse
import hashlib
import os
import re
import sys
import xml.etree.ElementTree as ET
from typing import Dict, List, Optional, Tuple

from pagespeed_test_framework import daemon_html_conformance as conf

# The skip of every item on a lane without the fixture
# (system/test_daemon_html_conformance.py, the provider fixture).
LANE_OFF_REASON = "lane fixture daemon_html_conformance not provided"
MODULE = "test_daemon_html_conformance"
STAMPS = ("run_id", "run_attempt", "port", "shard", "shards", "assignment_sha256")

Key = Tuple[str, str]


class UsageError(Exception):
    pass


def shard_files(n: int) -> List[str]:
    """Exactly the files the shard directory holds for N shards."""
    out = []
    for k in range(1, n + 1):
        out += [f"shard-{k}-of-{n}.xml", f"shard-{k}.rc", f"shard-{k}.log"]
    return out


def read_junit(path: str) -> Tuple[Dict[str, str], List[Tuple[Optional[Key], str, str, str]]]:
    """(suite properties, [(key or None, test name, outcome, skip message)])
    of one JUnit file; outcome is passed, failed or skipped. Raises
    ValueError on a file that does not parse or repeats a property."""
    try:
        root = ET.parse(path).getroot()
    except (ET.ParseError, OSError) as e:
        raise ValueError(f"{os.path.basename(path)}: not a JUnit file ({e})")
    props: Dict[str, str] = {}
    suites = [root] if root.tag == "testsuite" else list(root.iter("testsuite"))
    for suite in suites:
        # Only the suite's own properties: a testcase holds its own
        # <properties> (record_property), which must not stand in for a stamp.
        for prop in (p for block in suite.findall("properties") for p in block.findall("property")):
            name, value = prop.get("name", ""), prop.get("value", "")
            if name in props and props[name] != value:
                raise ValueError(f"{os.path.basename(path)}: property {name} given twice")
            props[name] = value
    cases = []
    for case in root.iter("testcase"):
        name = case.get("name", "")
        classname = case.get("classname", "")
        key = None
        if classname.split(".")[-1] == MODULE:
            key = conf.item_key(f"{MODULE}.py::{name}")
        tags = {child.tag for child in case}
        message = ""
        if tags & {"failure", "error"}:
            outcome = "failed"
        elif "skipped" in tags:
            outcome = "skipped"
            message = case.find("skipped").get("message", "")
        else:
            outcome = "passed"
        cases.append((key, f"{classname}::{name}", outcome, message))
    return props, cases


def merge(port: str, n: int, directory: str, run_id: str, attempt: str,
          lane_off: bool = False, env=None, cases: Optional[dict] = None) -> Tuple[List[str], List[str]]:
    """(problems, summary lines) of the shard directory. No problem means
    the shards ran the whole table exactly once."""
    env = os.environ if env is None else env
    cases = conf.load_cases() if cases is None else cases
    problems: List[str] = []
    kept, left, audit = conf.table_items(cases, port)
    assignment = conf.shard_rows(kept, audit, n, port)
    digest = conf.assignment_digest(assignment)
    rows: Dict[Key, dict] = {("live", r["id"]): r for r in kept}
    rows.update({("audit", r["id"]): r for r in audit})

    # The pins: no row leaves the lane's table, or the audit, unnoticed.
    if port in conf.CACHED_HTML_PORTS and len(kept) + len(left) != conf.LIVE_ROWS_THAT_RUN_CACHED_HTML:
        problems.append(f"{len(kept)} kept + {len(left)} left out live rows, pinned at "
                        f"{conf.LIVE_ROWS_THAT_RUN_CACHED_HTML}. {conf.PIN_HELP}")
    audit_ids = "\n".join(sorted(r["id"] for r in audit))
    if len(audit) != conf.MODE_AUDIT_ROWS or \
            hashlib.sha256(audit_ids.encode()).hexdigest() != conf.MODE_AUDIT_IDS_SHA256:
        problems.append(f"the mode audit has {len(audit)} copies that do not match the pinned "
                        f"{conf.MODE_AUDIT_ROWS} (MODE_AUDIT_IDS_SHA256, now "
                        f"{hashlib.sha256(audit_ids.encode()).hexdigest()}). {conf.PIN_HELP}")
    if env.get("PAGESPEED_DHC_PARTIAL") is not None:
        problems.append("PAGESPEED_DHC_PARTIAL is set: a sharded run is the whole table")

    # 1. The files: exactly the shards' own, each exit 0, each stamped.
    try:
        present = set(os.listdir(directory))
    except OSError as e:
        return problems + [f"{directory}: not readable ({e})"], []
    want = shard_files(n)
    problems += [f"{name}: missing" for name in want if name not in present]
    problems += [f"{name}: not a regular file" for name in want
                 if name in present and not os.path.isfile(os.path.join(directory, name))]
    problems += [f"{name}: not a file of this run's {n} shards" for name in sorted(present - set(want))]
    seen: Dict[Key, List[Tuple[int, str, str]]] = {}
    per_shard = []
    digests = set()
    for k in range(1, n + 1):
        rc_path = os.path.join(directory, f"shard-{k}.rc")
        rc = "no rc"
        if os.path.isfile(rc_path):
            with open(rc_path, "rb") as f:
                raw = f.read()
            try:
                rc = raw.decode("ascii").strip()
            except UnicodeDecodeError:
                rc = "unreadable"
                problems.append(f"shard {k}: exit status file is not ASCII text ({raw[:16]!r})")
            else:
                if rc != "0":
                    problems.append(f"shard {k}: exit status {rc!r}")
        xml_path = os.path.join(directory, f"shard-{k}-of-{n}.xml")
        if not os.path.isfile(xml_path):
            per_shard.append(f"shard {k}: no JUnit file (rc {rc})")
            continue
        try:
            props, items = read_junit(xml_path)
        except ValueError as e:
            problems.append(str(e))
            per_shard.append(f"shard {k}: unreadable JUnit file (rc {rc})")
            continue
        stamp = {"run_id": run_id, "port": port, "shard": str(k), "shards": str(n)}
        ran = props.get("run_attempt") or ""
        if not (re.fullmatch(r"[1-9][0-9]{0,3}", ran) and int(ran) <= int(attempt)):
            problems.append(f"shard {k}: stamped run_attempt={props.get('run_attempt')!r}, "
                            f"want 1 to {attempt}")
        for name, value in stamp.items():
            if props.get(name) != value:
                problems.append(f"shard {k}: stamped {name}={props.get(name)!r}, want {value!r}")
        digests.add(props.get("assignment_sha256"))
        counts = {"live": 0, "audit": 0}
        for key, name, outcome, message in items:
            if key is None:
                problems.append(f"shard {k}: {name} is not an item of the table")
                continue
            counts[key[0]] += 1
            seen.setdefault(key, []).append((k, outcome, message))
        per_shard.append(f"shard {k}: {counts['live']} live + {counts['audit']} audit items (rc {rc})")
    if digests - {digest}:
        problems.append(f"the shards report assignment digests {sorted(map(str, digests))}, "
                        f"this tree gives {digest}")

    # 2 and 3. Each live row the lane keeps and each audit copy, once, in its shard.
    for key in sorted(set(seen) - set(rows)):
        what = "live row the lane keeps" if key[0] == "live" else "audit copy"
        problems.append(f"{key[0]} {key[1]}: ran, but is not a {what} on the {port} lane")
    for key in sorted(rows):
        runs = seen.get(key, [])
        if not runs:
            problems.append(f"{key[0]} {key[1]}: missing (assigned to shard {assignment[key]})")
        elif len(runs) > 1:
            problems.append(f"{key[0]} {key[1]}: ran {len(runs)} times "
                            f"(shards {', '.join(str(s) for s, _, _ in runs)})")
        elif runs[0][0] != assignment[key]:
            problems.append(f"{key[0]} {key[1]}: ran in shard {runs[0][0]}, "
                            f"assigned to shard {assignment[key]}")

    # 4. The outcomes: a skip exactly where the lane allows one, with its
    # reason; every other item passed. Without the lane, every item skipped.
    totals = {kind: {"passed": 0, "failed": 0, "skipped": 0} for kind in conf.SHARD_KINDS}
    for key in sorted(rows):
        runs = seen.get(key, [])
        if len(runs) != 1:
            continue
        _, outcome, message = runs[0]
        totals[key[0]][outcome] += 1
        if lane_off:
            want_skip = LANE_OFF_REASON
        else:
            want_skip = conf.skip_reason(rows[key], port)
        if want_skip is None and outcome != "passed":
            problems.append(f"{key[0]} {key[1]}: {outcome}"
                            + (f" ({message})" if message else "") + ", must pass")
        elif want_skip is not None and (outcome != "skipped" or message != want_skip):
            problems.append(f"{key[0]} {key[1]}: {outcome}"
                            + (f" ({message})" if message else "")
                            + f", must be skipped with {want_skip!r}")

    live, aud = totals["live"], totals["audit"]
    summary = [
        f"HTML cache conformance on the {port} lane: {sum(live.values())} rows, "
        f"{live['passed']} passed, {live['failed']} failed, {live['skipped']} skipped, "
        f"{len(left)} for other ports deselected",
        f"HTML cache conformance mode audit on the {port} lane: {sum(aud.values())} copies, "
        f"{aud['passed']} passed, {aud['failed']} failed, {aud['skipped']} skipped",
        f"HTML cache conformance in {n} shards, assignment sha256 {digest}"
        + (", lane off (every item skipped: no daemon_html_conformance fixture)" if lane_off else ""),
    ] + [f"  {line}" for line in per_shard]
    return problems, summary


def _shards(value: str) -> int:
    if not re.fullmatch(r"[0-9]+", value or "") or not 1 <= int(value) <= conf.SHARD_MAX:
        raise UsageError(f"--shards {value!r}: need a number from 1 to {conf.SHARD_MAX}")
    return int(value)


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--port", required=True, choices=sorted(conf.CACHED_HTML_PORTS))
    parser.add_argument("--shards", required=True)
    parser.add_argument("--dir", required=True)
    parser.add_argument("--run-id", default=os.environ.get("GITHUB_RUN_ID", ""))
    parser.add_argument("--attempt", default=os.environ.get("GITHUB_RUN_ATTEMPT", ""))
    parser.add_argument("--lane-off", action="store_true")
    args = parser.parse_args(argv)
    try:
        n = _shards(args.shards)
        if not args.run_id or not args.attempt:
            raise UsageError("no run id or attempt (--run-id/--attempt, or GITHUB_RUN_ID/"
                             "GITHUB_RUN_ATTEMPT)")
        if not re.fullmatch(r"[1-9][0-9]*", args.attempt):
            raise UsageError(f"--attempt {args.attempt!r}: need a number")
        if not os.path.isdir(args.dir):
            raise UsageError(f"--dir {args.dir}: not a directory")
    except UsageError as e:
        print(f"conformance_shard_merge: {e}", file=sys.stderr)
        return 2
    problems, summary = merge(args.port, n, args.dir, args.run_id, args.attempt, args.lane_off)
    for line in summary:
        print(line)
    for line in problems:
        print(f"HTML cache conformance shard merge: {line}")
    if problems:
        print(f"HTML cache conformance shard merge FAILED: {len(problems)} problem(s)")
        return 1
    print("HTML cache conformance shard merge: every item ran exactly once")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
