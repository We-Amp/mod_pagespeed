#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Check a rebuilt NVD snapshot before it may replace the committed one.

    check_snapshot_refresh.py NEW CURRENT [--max-bytes N] [--pr]

NEW is the rebuilt snapshot, CURRENT the committed one on master. NEW is
accepted only if it is a regular file within the size limit, valid JSON of a
known schema, carries a `generated` stamp from the last two days, every entry
has an id, and it loses nothing CURRENT has:

  * every CPE of CURRENT is present;
  * no CPE loses a CVE id that CURRENT lists for it (the snapshot keeps a
    rejected CVE as an entry with vulnStatus Rejected, so a rejection is not
    a loss);
  * every OSV feed of CURRENT is present, with no fewer entries and no lost
    entry id;
  * every dep CURRENT lists in `osv_pins` is present; where its pin and
    commit are unchanged, the commit's OSV records lose no id, and every
    pinned commit has its records in `osv_commits`.

There is no tolerance. When NVD legitimately moves a CVE off a CPE (or drops
it from the CPE's results), the refresh fails with the ids listed; a person
then rebuilds the snapshot by hand and the removal is reviewed in that pull
request. An emptied or shrunk list can therefore never reach master unseen.

--pr is the pull-request mode: NEW is the snapshot a pull request commits,
CURRENT the one on its base. Every rule above applies except the age of the
`generated` stamp (a pull request can stay open for days; the stamp must still
be well-formed, and no earlier than the base snapshot's stamp, so an older
entry in the removals file cannot be reused by backdating the stamp). The pull-request pipeline runs it when a pull request changes
the snapshot, so a hand edit cannot drop an entry without that being listed.

Stdlib only, and it imports nothing from the tree: the write job of
nvd-snapshot-refresh.yml runs it with `python3 -I`. Exit 0 = accepted,
1 = rejected (reasons on stderr), 2 = usage, 3 = with --removals only:
rejected only because entries were dropped, every other rule passed, and
every dropped item is listed in the removals file for the new snapshot's
date. Whether a problem is a drop is tagged where check() finds it, never
read from its text. The pull-request step accepts exit 3 only together with
the nvd-snapshot-removal-reviewed label, never exit 1.
"""

import argparse
import json
import os
import re
import sys
from datetime import datetime, timezone

SCHEMAS = (1, 2, 3)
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


WHOLE = "*"  # a removal item for a whole CPE, feed or OSV pin


class Problem(str):
    """One reason a snapshot is rejected. The text is what is printed; `kind`
    is "loss" for an entry the snapshot drops, "invalid" for anything else,
    and a loss carries `items`: the (scope, id) pairs it drops, scope being
    the CPE, "feed <url>" or "OSV <dep>", id the CVE, entry or record id, or
    WHOLE for the CPE, feed or pin itself. A loss with no items (a feed that
    lost entries without losing an id) cannot be waived."""

    def __new__(cls, text, kind="invalid", items=()):
        obj = super().__new__(cls, text)
        obj.kind = kind
        obj.items = tuple(items)
        return obj


def _loss(text, items):
    return Problem(text, "loss", items)


def is_loss(problem):
    """Whether a problem from check() is a dropped entry, as tagged where the
    problem was found (never read from its text)."""
    return getattr(problem, "kind", "invalid") == "loss"


def _stamp(value):
    """A `generated` stamp -> datetime; datetime.min when unreadable."""
    try:
        return datetime.strptime(value, "%Y-%m-%dT%H:%M:%SZ")
    except (TypeError, ValueError):
        return datetime.min


def check(new_doc, cur_doc, now=None, pr=False):
    """Compare two parsed snapshots -> list of problems (empty = accepted).
    `pr` skips the age window of the `generated` stamp and instead requires
    it to be no earlier than the base snapshot's stamp (see --pr)."""
    problems = []
    now = now or datetime.now(timezone.utc)
    if new_doc.get("schema") not in SCHEMAS:
        problems.append(f"unknown schema {new_doc.get('schema')!r}")
    try:
        when = datetime.strptime(new_doc.get("generated", ""),
                                 "%Y-%m-%dT%H:%M:%SZ")
        age = (now - when.replace(tzinfo=timezone.utc)).total_seconds()
        if not pr and not -FUTURE_SKEW_SECONDS <= age <= MAX_STAMP_AGE_SECONDS:
            problems.append(f"generated stamp {new_doc['generated']} is not "
                            f"from this run")
        if pr and when < _stamp(cur_doc.get("generated")):
            problems.append(f"generated stamp {new_doc['generated']} is "
                            f"earlier than the base snapshot's "
                            f"{cur_doc.get('generated')}")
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
            problems.append(_loss(f"{cpe}: CPE dropped", [(cpe, WHOLE)]))
            continue
        cur_ids, _ = _vuln_ids(cur_cpes[cpe])
        new_ids, _ = _vuln_ids(new_cpes[cpe])
        lost = sorted(cur_ids - new_ids)
        if lost:
            problems.append(_loss(f"{cpe}: {len(lost)} CVE(s) dropped: "
                                  f"{', '.join(lost)}",
                                  [(cpe, cid) for cid in lost]))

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
            problems.append(_loss(f"feed {url}: dropped",
                                  [(f"feed {url}", WHOLE)]))
            continue
        cur_n = len(cur_feeds[url] or [])
        new_n = len(new_feeds[url] or [])
        lost = sorted(_feed_ids(cur_feeds[url])[0] - _feed_ids(new_feeds[url])[0])
        if new_n < cur_n:
            # Waivable through the lost ids; a count drop with no lost id
            # (duplicates removed) has no items, so it cannot be waived.
            problems.append(_loss(f"feed {url}: {new_n} entries, fewer than "
                                  f"the {cur_n} committed",
                                  [(f"feed {url}", i) for i in lost]))
        if lost:
            problems.append(_loss(f"feed {url}: {len(lost)} entr(y/ies) "
                                  f"dropped: {', '.join(lost)}",
                                  [(f"feed {url}", i) for i in lost]))

    new_pins = new_doc.get("osv_pins") or {}
    new_commits = new_doc.get("osv_commits") or {}
    cur_pins = cur_doc.get("osv_pins") or {}
    cur_commits = cur_doc.get("osv_commits") or {}
    if not isinstance(new_pins, dict) or not isinstance(new_commits, dict):
        problems.append("osv_pins or osv_commits is not a map")
        new_pins, new_commits = {}, {}
    for dep in sorted(new_pins):
        sha = (new_pins[dep] or {}).get("commit") \
            if isinstance(new_pins[dep], dict) else None
        if not isinstance(sha, str) or sha not in new_commits:
            problems.append(f"OSV {dep}: no records for its commit {sha!r}")
            continue
        _, missing = _feed_ids(new_commits[sha])
        if missing:
            problems.append(f"OSV {dep}: {missing} record(s) without an id")
    for dep in sorted(cur_pins):
        if dep not in new_pins:
            problems.append(_loss(f"OSV {dep}: pin dropped",
                                  [(f"OSV {dep}", WHOLE)]))
            continue
        old, new = cur_pins[dep] or {}, new_pins[dep] or {}
        if (old.get("pin"), old.get("commit")) != (new.get("pin"),
                                                   new.get("commit")):
            # The pin (or the commit its tag names) changed on master since
            # the committed snapshot. The records are then those of another
            # commit: a fixed issue legitimately drops out, so a "lost" record
            # says nothing about the refresh. The new commit's records still
            # have to be present (checked above), and the per-PR scan reads
            # them with the new pin.
            continue
        sha = old.get("commit")
        lost = sorted(_feed_ids(cur_commits.get(sha))[0]
                      - _feed_ids(new_commits.get(sha))[0])
        if lost:
            problems.append(_loss(f"OSV {dep}: {len(lost)} record(s) "
                                  f"dropped: {', '.join(lost)}",
                                  [(f"OSV {dep}", i) for i in lost]))
    return [p if isinstance(p, Problem) else Problem(p) for p in problems]


DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


def load_removals(path):
    """The reviewed removals file -> ({(scope, id, snapshot date)}, errors).

    JSON: {"removals": [{"scope", "id", "snapshot", "reason"}, ...]}, where
    scope and id name a dropped item as check() reports it (the CPE and CVE
    id; "feed <url>" and the entry id; "OSV <dep>" and the record id; id "*"
    for a whole CPE, feed or pin), snapshot is the YYYY-MM-DD date of the
    `generated` stamp of the snapshot that drops it, and reason says why.
    """
    with open(path) as f:
        doc = json.load(f)
    rows = doc.get("removals") if isinstance(doc, dict) else None
    if not isinstance(rows, list):
        return set(), [f"{path}: removals must be a list"]
    out, errors = set(), []
    for i, row in enumerate(rows):
        fields = {k: row.get(k) if isinstance(row, dict) else None
                  for k in ("scope", "id", "snapshot", "reason")}
        bad = [k for k, v in fields.items()
               if not isinstance(v, str) or not v.strip()]
        if bad or not DATE_RE.match(fields["snapshot"]):
            errors.append(f"{path}: removals[{i}] needs a non-empty scope, "
                          f"id and reason and a YYYY-MM-DD snapshot date")
            continue
        out.add((fields["scope"], fields["id"], fields["snapshot"]))
    return out, errors


def waivable(problems, reviewed, snapshot_date):
    """-> (True, []) when every problem is a loss whose every item is listed
    in `reviewed` for `snapshot_date`; else (False, unlisted items)."""
    unlisted = []
    for p in problems:
        if not is_loss(p) or not p.items:
            return False, []
        unlisted += [it for it in p.items
                     if (it[0], it[1], snapshot_date) not in reviewed]
    return not unlisted, unlisted


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("new")
    ap.add_argument("current")
    ap.add_argument("--max-bytes", type=int, default=1500000)
    ap.add_argument("--pr", action="store_true",
                    help="pull-request mode: no age limit on the stamp")
    ap.add_argument("--removals",
                    help="reviewed removals file (see load_removals): exit 3 "
                         "when the only problems are drops it lists for the "
                         "new snapshot's date")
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
    problems = check(new_doc, cur_doc, pr=args.pr)
    if problems:
        print("rejected:", file=sys.stderr)
        for p in problems:
            print(f"  {p}", file=sys.stderr)
        if not args.removals:
            return 1
        try:
            reviewed, errors = load_removals(args.removals)
        except (OSError, ValueError) as exc:
            reviewed, errors = set(), [f"{args.removals}: {exc}"]
        for e in errors:
            print(f"  {e}", file=sys.stderr)
        date = str(new_doc.get("generated", ""))[:10]
        ok, unlisted = waivable(problems, reviewed, date)
        if errors or not DATE_RE.match(date) or not ok:
            for scope, item in unlisted:
                print(f"  not in {args.removals} for snapshot {date}: "
                      f"{scope} {item}", file=sys.stderr)
            return 1
        print(f"every dropped item is listed in {args.removals} for snapshot "
              f"{date}", file=sys.stderr)
        return 3
    n = sum(len(v) for v in new_doc["cpes"].values())
    print(f"accepted: {len(new_doc['cpes'])} CPEs, {n} CVEs, "
          f"{len(new_doc.get('osv_feeds') or {})} feed(s), "
          f"{len(new_doc.get('osv_pins') or {})} OSV pin(s), generated "
          f"{new_doc['generated']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
