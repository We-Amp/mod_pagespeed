#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Check a rebuilt NVD snapshot before it may replace the committed one.

    check_snapshot_refresh.py NEW CURRENT [--max-bytes N]

NEW is the rebuilt snapshot, CURRENT the committed one on master. NEW is
accepted only if it is a regular file within the size limit, valid JSON of a
known schema, carries a `generated` stamp from the last two days, every entry
has an id, and it loses nothing CURRENT has:

  * every CPE of CURRENT is present;
  * no CPE loses a CVE id that CURRENT lists for it (the snapshot keeps a
    rejected CVE as an entry with vulnStatus Rejected, so a rejection is not
    a loss);
  * every OSV feed of CURRENT is present, with no fewer entries and no lost
    entry id.

There is no tolerance. When NVD legitimately moves a CVE off a CPE (or drops
it from the CPE's results), the refresh fails with the ids listed; a person
then rebuilds the snapshot by hand and the removal is reviewed in that pull
request. An emptied or shrunk list can therefore never reach master unseen.

Stdlib only, and it imports nothing from the tree: the write job of
nvd-snapshot-refresh.yml runs it with `python3 -I`. Exit 0 = accepted,
1 = rejected (reasons on stderr), 2 = usage.
"""

import argparse
import json
import os
import sys
from datetime import datetime, timezone

SCHEMAS = (1, 2)
MAX_STAMP_AGE_SECONDS = 2 * 86400
FUTURE_SKEW_SECONDS = 3600


def _vuln_ids(vulns):
    """-> (set of ids, number of entries without an id)."""
    ids, missing = set(), 0
    for v in vulns if isinstance(vulns, list) else []:
        cid = v.get("cve", {}).get("id") if isinstance(v, dict) else None
        if isinstance(cid, str) and cid:
            ids.add(cid)
        else:
            missing += 1
    return ids, missing


def _feed_ids(entries):
    ids, missing = set(), 0
    for e in entries if isinstance(entries, list) else []:
        eid = e.get("id") if isinstance(e, dict) else None
        if isinstance(eid, str) and eid:
            ids.add(eid)
        else:
            missing += 1
    return ids, missing


def check(new_doc, cur_doc, now=None):
    """Compare two parsed snapshots -> list of problems (empty = accepted)."""
    problems = []
    now = now or datetime.now(timezone.utc)
    if new_doc.get("schema") not in SCHEMAS:
        problems.append(f"unknown schema {new_doc.get('schema')!r}")
    try:
        when = datetime.strptime(new_doc.get("generated", ""),
                                 "%Y-%m-%dT%H:%M:%SZ")
        age = (now - when.replace(tzinfo=timezone.utc)).total_seconds()
        if not -FUTURE_SKEW_SECONDS <= age <= MAX_STAMP_AGE_SECONDS:
            problems.append(f"generated stamp {new_doc['generated']} is not "
                            f"from this run")
    except (TypeError, ValueError):
        problems.append(f"unreadable generated stamp "
                        f"{new_doc.get('generated')!r}")

    new_cpes = new_doc.get("cpes")
    if not isinstance(new_cpes, dict) or not new_cpes:
        problems.append("snapshot has no CPEs")
        new_cpes = {}
    cur_cpes = cur_doc.get("cpes") or {}
    for cpe in sorted(new_cpes):
        _, missing = _vuln_ids(new_cpes[cpe])
        if missing:
            problems.append(f"{cpe}: {missing} entr(y/ies) without a CVE id")
    for cpe in sorted(cur_cpes):
        if cpe not in new_cpes:
            problems.append(f"{cpe}: CPE dropped")
            continue
        cur_ids, _ = _vuln_ids(cur_cpes[cpe])
        new_ids, _ = _vuln_ids(new_cpes[cpe])
        lost = sorted(cur_ids - new_ids)
        if lost:
            problems.append(f"{cpe}: {len(lost)} CVE(s) dropped: "
                            f"{', '.join(lost)}")

    new_feeds = new_doc.get("osv_feeds") or {}
    cur_feeds = cur_doc.get("osv_feeds") or {}
    if not isinstance(new_feeds, dict):
        problems.append("osv_feeds is not a map")
        new_feeds = {}
    for url in sorted(new_feeds):
        _, missing = _feed_ids(new_feeds[url])
        if missing:
            problems.append(f"feed {url}: {missing} entr(y/ies) without an id")
    for url in sorted(cur_feeds):
        if url not in new_feeds:
            problems.append(f"feed {url}: dropped")
            continue
        cur_n = len(cur_feeds[url] or [])
        new_n = len(new_feeds[url] or [])
        if new_n < cur_n:
            problems.append(f"feed {url}: {new_n} entries, fewer than the "
                            f"{cur_n} committed")
        lost = sorted(_feed_ids(cur_feeds[url])[0] - _feed_ids(new_feeds[url])[0])
        if lost:
            problems.append(f"feed {url}: {len(lost)} entr(y/ies) dropped: "
                            f"{', '.join(lost)}")
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("new")
    ap.add_argument("current")
    ap.add_argument("--max-bytes", type=int, default=1500000)
    args = ap.parse_args(argv)
    if not os.path.isfile(args.new) or os.path.islink(args.new):
        print("rejected: the new snapshot is missing or not a regular file",
              file=sys.stderr)
        return 1
    size = os.path.getsize(args.new)
    if size > args.max_bytes:
        print(f"rejected: the new snapshot is {size} bytes, over "
              f"{args.max_bytes}", file=sys.stderr)
        return 1
    try:
        with open(args.new) as f:
            new_doc = json.load(f)
        with open(args.current) as f:
            cur_doc = json.load(f)
    except (OSError, ValueError) as exc:
        print(f"rejected: {exc}", file=sys.stderr)
        return 1
    if not isinstance(new_doc, dict) or not isinstance(cur_doc, dict):
        print("rejected: a snapshot is not a JSON object", file=sys.stderr)
        return 1
    problems = check(new_doc, cur_doc)
    if problems:
        print("rejected:", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        return 1
    n = sum(len(v) for v in new_doc["cpes"].values())
    print(f"accepted: {len(new_doc['cpes'])} CPEs, {n} CVEs, "
          f"{len(new_doc.get('osv_feeds') or {})} feed(s), generated "
          f"{new_doc['generated']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
