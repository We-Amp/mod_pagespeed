#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Unit tests for tools/dependency/cve_scan.py and validate-deps.py.

Covers the upstream-OSV-feed "fixed in pin" rule and the cve-ignore.yaml
`fixed_in` field (#1095): version comparison, OSV feed parsing (fixture trimmed
from https://curl.se/docs/vuln.json), the drop rule including curl's backport
ranges, the NVD-only fallback when the feed is absent or malformed, the
snapshot round trip, the validator's cve-ignore.yaml checks: fixed_in
consistency and staleness of every entry (#1104), the scanner-identity check
(every dep has a CPE, a source repository or a reasoned exemption) and the
SBOM's cpe23Type references.

Stdlib only (no pytest needed):
    python3 test/tools/dependency/cve_scan_test.py
"""

import contextlib
import importlib.util
import io
import json
import os
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from unittest import mock

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
DEP_DIR = os.path.join(REPO_ROOT, "tools", "dependency")
FIXTURE = os.path.join(HERE, "testdata", "curl-vuln-trimmed.json")
FEED_URL = "https://curl.se/docs/vuln.json"

sys.path.insert(0, DEP_DIR)
import cve_scan  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "validate_deps", os.path.join(DEP_DIR, "validate-deps.py"))
validate_deps = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(validate_deps)

import check_snapshot_refresh  # noqa: E402

V = cve_scan.parse_version


def load_fixture():
    with open(FIXTURE) as f:
        return json.load(f)


def feed_index():
    return cve_scan.osv_index(cve_scan.minimize_osv_feed(load_fixture()))


def nvd(cid, score=7.5, published="2026-09-06T00:00:00.000"):
    """A snapshot-shaped (minimized) NVD record."""
    return {"cve": {
        "id": cid, "published": published,
        "descriptions": [{"lang": "en", "value": f"{cid} description"}],
        "metrics": {"cvssMetricV31": [{"cvssData": {
            "baseScore": score, "baseSeverity": "HIGH"}}]},
    }}


REL_8_22 = datetime(2026, 9, 2, tzinfo=timezone.utc)


class VersionTest(unittest.TestCase):

    def test_numeric_not_lexicographic(self):
        self.assertLess(V("8.9.0"), V("8.10.0"))  # "8.9.0" > "8.10.0" as text
        self.assertLess(V("7.64.1"), V("8.0.0"))
        self.assertGreater(V("8.22.0"), V("8.21.99"))

    def test_trailing_zeros_equal(self):
        self.assertEqual(V("8.22"), V("8.22.0"))
        self.assertEqual(V("1.1.4"), V("1.1.4.0"))
        self.assertLess(V("8.22"), V("8.22.1"))

    def test_leading_v_and_zero(self):
        self.assertEqual(V("v1.37.5"), V("1.37.5"))
        self.assertEqual(V("0"), ())  # OSV `introduced: "0"`
        self.assertLess(V("0"), V("0.0.1"))

    def test_unorderable(self):
        for bad in ("2.1.12-stable", "f97695a50e11f5ff6719e129a466bf9204b64a7f",
                    "2025-11-05", "", "8..1", "8.x", None, 8):
            self.assertIsNone(V(bad), bad)


class OsvParseTest(unittest.TestCase):

    def test_fixture_minimizes(self):
        entries = cve_scan.minimize_osv_feed(load_fixture())
        self.assertEqual([e["id"] for e in entries], sorted(
            ["CURL-CVE-2026-19931", "CURL-CVE-2026-8286",
             "CURL-CVE-2026-5773", "CURL-CVE-2000-0973"]))
        e = next(x for x in entries if x["id"] == "CURL-CVE-2026-19931")
        self.assertEqual(e["aliases"], ["CVE-2026-19931"])
        # GIT range + versions/prose dropped; SEMVER events kept in feed order.
        self.assertEqual(len(e["ranges"]), 1)
        self.assertEqual(e["ranges"][0]["type"], "SEMVER")
        self.assertEqual(e["ranges"][0]["events"][-2:],
                         [{"introduced": "8.21.0"}, {"fixed": "8.22.0"}])
        self.assertEqual(set(e), {"id", "aliases", "ranges"})

    def test_deterministic(self):
        raw = load_fixture()
        a = cve_scan.minimize_osv_feed(raw)
        b = cve_scan.minimize_osv_feed(list(reversed(raw)))
        self.assertEqual(json.dumps(a, sort_keys=True),
                         json.dumps(b, sort_keys=True))

    def test_record_without_cve_alias_dropped(self):
        raw = load_fixture() + [{"id": "CURL-NOCVE-1", "aliases": [],
                                 "affected": []}]
        ids = [e["id"] for e in cve_scan.minimize_osv_feed(raw)]
        self.assertNotIn("CURL-NOCVE-1", ids)

    def test_cve_id_as_record_id(self):
        entries = cve_scan.minimize_osv_feed([{"id": "CVE-2030-1",
                                               "affected": []}])
        self.assertEqual(entries[0]["aliases"], ["CVE-2030-1"])

    def test_unparseable_shapes_raise(self):
        for bad in ({"not": "a list"}, "text", [1, 2], [],
                    [{"id": "X", "aliases": "CVE-1"}],
                    [{"id": "CVE-1", "affected": "nope"}]):
            with self.assertRaises(cve_scan.OsvFeedError, msg=repr(bad)):
                cve_scan.minimize_osv_feed(bad)

    def test_index_rejects_malformed_snapshot_entries(self):
        for bad in (None, [], "x", [{"aliases": "CVE-1", "ranges": []}],
                    [{"aliases": ["CVE-1"]}]):
            with self.assertRaises(cve_scan.OsvFeedError, msg=repr(bad)):
                cve_scan.osv_index(bad)


class DropRuleTest(unittest.TestCase):

    def setUp(self):
        self.idx = feed_index()

    def fixed(self, cve, pin):
        return cve_scan.osv_fixed_in_pin(self.idx.get(cve), pin)

    def test_fixed_in_the_pin(self):
        self.assertEqual(self.fixed("CVE-2026-19931", "8.22.0"), "8.22.0")
        self.assertEqual(self.fixed("CVE-2026-19931", "8.23.1"), "8.22.0")
        self.assertEqual(self.fixed("CVE-2026-5773", "8.22.0"), "8.20.0")

    def test_backport_below_pin_does_not_count(self):
        # 8.20.1 (a backport on the 8.20 branch) is <= 8.21.0, but 8.21.0 is
        # inside [introduced 8.21.0, fixed 8.22.0): affected, finding stands.
        self.assertIsNone(self.fixed("CVE-2026-19931", "8.21.0"))
        self.assertIsNone(self.fixed("CVE-2026-19931", "8.20.0"))
        # The backport release itself is fixed.
        self.assertEqual(self.fixed("CVE-2026-19931", "8.20.1"), "8.20.1")

    def test_empty_interval_on_tie(self):
        # CVE-2026-8286 lists `introduced 8.21.0, fixed 8.21.0` (empty).
        self.assertEqual(self.fixed("CVE-2026-8286", "8.21.0"), "8.21.0")
        self.assertIsNone(self.fixed("CVE-2026-8286", "8.20.0"))

    def test_unknown_or_unorderable_stands(self):
        self.assertIsNone(self.fixed("CVE-2099-0001", "8.22.0"))  # not in feed
        self.assertIsNone(self.fixed("CVE-2026-19931", "curl-8_22_0"))
        weird = [{"aliases": ["CVE-1"], "ranges": [{"type": "SEMVER", "events": [
            {"introduced": "0"}, {"fixed": "8.22.0-rc1"}]}]}]
        self.assertIsNone(cve_scan.osv_fixed_in_pin(weird, "8.22.0"))

    def test_before_introduced_is_not_fixed_in_pin(self):
        # Not affected, but there is no fix <= pin: not "fixed in pin".
        self.assertIsNone(self.fixed("CVE-2026-19931", "7.0.0"))

    def test_last_affected(self):
        e = [{"aliases": ["CVE-1"], "ranges": [{"type": "SEMVER", "events": [
            {"introduced": "1.0"}, {"last_affected": "1.4"}]}]}]
        # last_affected alone is not a fix event: never "fixed in pin".
        self.assertIsNone(cve_scan.osv_fixed_in_pin(e, "1.4"))
        self.assertIsNone(cve_scan.osv_fixed_in_pin(e, "1.5"))

    def test_any_record_affected_wins(self):
        a = {"aliases": ["CVE-1"], "ranges": [{"type": "SEMVER", "events": [
            {"introduced": "0"}, {"fixed": "2.0"}]}]}
        b = {"aliases": ["CVE-1"], "ranges": [{"type": "SEMVER", "events": [
            {"introduced": "2.5"}, {"fixed": "3.0"}]}]}
        self.assertEqual(cve_scan.osv_fixed_in_pin([a], "2.6"), "2.0")
        self.assertIsNone(cve_scan.osv_fixed_in_pin([a, b], "2.6"))


class EvaluateDepTest(unittest.TestCase):

    VULNS = [nvd("CVE-2026-19931", 9.8), nvd("CVE-2099-0001", 5.0),
             nvd("CVE-2026-5773", 7.5, published="2026-05-13T00:00:00.000")]

    def run_eval(self, version="8.22.0", ignores=None, idx="feed"):
        if idx == "feed":
            idx = feed_index()
        return cve_scan.evaluate_dep("curl", version, REL_8_22, self.VULNS,
                                     4.0, ignores or {}, idx, FEED_URL)

    def test_feed_drops_and_reports(self):
        findings, fixed, used, _ = self.run_eval()
        self.assertEqual([f["cve"] for f in findings], ["CVE-2099-0001"])
        self.assertEqual([(f["cve"], f["fixed"], f["feed"]) for f in fixed],
                         [("CVE-2026-19931", "8.22.0", FEED_URL)])
        self.assertEqual(used, [])

    def test_date_filter_still_first(self):
        # CVE-2026-5773 predates release_date: neither finding nor fixed row.
        findings, fixed, _, _ = self.run_eval()
        self.assertNotIn("CVE-2026-5773",
                         [f["cve"] for f in findings + fixed])

    def test_affected_pin_keeps_finding(self):
        findings, fixed, _, _ = self.run_eval(version="8.21.0")
        self.assertIn("CVE-2026-19931", [f["cve"] for f in findings])
        self.assertEqual(fixed, [])

    def test_no_feed_is_nvd_only(self):
        findings, fixed, _, _ = self.run_eval(idx=None)
        self.assertEqual(sorted(f["cve"] for f in findings),
                         ["CVE-2026-19931", "CVE-2099-0001"])
        self.assertEqual(fixed, [])

    def test_fixed_in_ignore(self):
        entry = {"cve": "CVE-2099-0001", "dep": "curl", "justification": "j",
                 "fixed_in": "8.22.0"}
        ign = {("CVE-2099-0001", "curl"): entry}
        findings, _, used, inapp = self.run_eval(ignores=ign)
        self.assertEqual(findings, [])
        self.assertEqual(used, ["CVE-2099-0001"])
        self.assertEqual(inapp, [])
        # Pin below fixed_in: the entry does not apply, the finding stands.
        findings, _, used, inapp = self.run_eval(version="8.21.0", ignores=ign)
        self.assertIn("CVE-2099-0001", [f["cve"] for f in findings])
        self.assertEqual(used, [])
        self.assertEqual(inapp, ["CVE-2099-0001"])

    def test_ignore_applies(self):
        f = cve_scan.ignore_applies
        self.assertTrue(f({"justification": "j"}, "deadbeef"))
        self.assertTrue(f({"fixed_in": "8.22.0"}, "8.22.0"))
        self.assertTrue(f({"fixed_in": "8.22.0"}, "8.22.1"))
        self.assertTrue(f({"fixed_in": "8.9.0"}, "8.10.0"))
        self.assertFalse(f({"fixed_in": "8.22.0"}, "8.21.0"))
        self.assertFalse(f({"fixed_in": "8.22.0"}, "deadbeef"))
        self.assertFalse(f({"fixed_in": "latest"}, "8.22.0"))


class ScanFallbackTest(unittest.TestCase):
    """scan() end to end on an in-memory snapshot, with repo inputs mocked."""

    CPE = "cpe:2.3:a:haxx:curl"

    def setUp(self):
        cpe_map = {"curl": {"cpe": self.CPE, "release_date": "2026-09-02",
                            "osv_feed": FEED_URL}}
        self.ignores = {}
        patches = [
            mock.patch.object(cve_scan, "load_cpe_map",
                              lambda *a, **k: cpe_map),
            mock.patch.object(cve_scan, "load_ignores",
                              lambda *a, **k: self.ignores),
            mock.patch.object(cve_scan, "load_cpp_deps",
                              lambda: [("curl", "8.22.0")]),
        ]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)
        self.cpes = {self.CPE: [nvd("CVE-2026-19931", 9.8)]}

    def scan(self, feeds):
        results, _ = cve_scan.scan(snapshot=self.cpes, snapshot_feeds=feeds)
        return results[0]

    def test_with_feed(self):
        r = self.scan({FEED_URL: cve_scan.minimize_osv_feed(load_fixture())})
        self.assertEqual(r["findings"], [])
        self.assertEqual([f["cve"] for f in r["fixed_in_pin"]],
                         ["CVE-2026-19931"])
        self.assertEqual(r["osv_feed_status"], "ok")

    def test_feed_absent_falls_back(self):
        for feeds in ({}, None):
            r = self.scan(feeds)
            self.assertEqual([f["cve"] for f in r["findings"]],
                             ["CVE-2026-19931"])
            self.assertEqual(r["fixed_in_pin"], [])
            self.assertIn("unavailable", r["osv_feed_status"])
            self.assertNotIn("error", r)  # evaluated, so --fail-on still gates

    def test_feed_malformed_falls_back(self):
        r = self.scan({FEED_URL: "garbage"})
        self.assertEqual([f["cve"] for f in r["findings"]], ["CVE-2026-19931"])
        self.assertIn("unavailable", r["osv_feed_status"])

    def test_report_prints_section_and_warning(self):
        ok = self.scan({FEED_URL: cve_scan.minimize_osv_feed(load_fixture())})
        bad = self.scan({})
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            cve_scan.print_table([ok], "medium")
        self.assertIn("Fixed in pin per upstream feed (1)", buf.getvalue())
        self.assertIn("fixed=8.22.0", buf.getvalue())
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            total = cve_scan.print_table([bad], "medium")
        self.assertEqual(total, 1)
        self.assertIn("WARNING: upstream OSV feed", buf.getvalue())


class SnapshotTest(unittest.TestCase):

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.path = os.path.join(self.tmp.name, "snap.json")
        self.cpes = {"cpe:2.3:a:haxx:curl": [nvd("CVE-2026-19931")]}
        self.entries = cve_scan.minimize_osv_feed(load_fixture())

    def build(self, feeds):
        with contextlib.redirect_stderr(io.StringIO()):
            return cve_scan.build_snapshot(self.cpes, self.path, feeds=feeds)

    def test_round_trip(self):
        self.build({FEED_URL: self.entries})
        cpes, feeds = cve_scan.load_snapshot_doc(self.path)
        self.assertEqual(cpes, self.cpes)
        self.assertEqual(feeds[FEED_URL], self.entries)
        with open(self.path) as f:
            self.assertEqual(json.load(f)["schema"], cve_scan.SNAPSHOT_SCHEMA)

    def test_failed_fetch_carries_previous_feed_forward(self):
        self.build({FEED_URL: self.entries})
        self.build({FEED_URL: None})
        self.assertEqual(cve_scan.load_snapshot_doc(self.path)[1][FEED_URL],
                         self.entries)

    def test_failed_fetch_without_previous_is_absent(self):
        self.build({FEED_URL: None})
        self.assertEqual(cve_scan.load_snapshot_doc(self.path)[1], {})

    def test_schema1_loads_without_feeds(self):
        with open(self.path, "w") as f:
            json.dump({"schema": 1, "cpes": self.cpes}, f)
        self.assertEqual(cve_scan.load_snapshot_doc(self.path),
                         (self.cpes, {}))

    def test_unknown_schema_rejected(self):
        with open(self.path, "w") as f:
            json.dump({"schema": 99, "cpes": {}}, f)
        with self.assertRaises(RuntimeError):
            cve_scan.load_snapshot_doc(self.path)


class SnapshotAgeTest(unittest.TestCase):
    """The --snapshot scan warns on an old mirror and refuses an expired one."""

    NOW = datetime(2026, 12, 12, 12, 0, 0, tzinfo=timezone.utc)

    def stamp(self, days):
        t = self.NOW.timestamp() - days * 86400
        return datetime.fromtimestamp(t, timezone.utc).strftime(
            "%Y-%m-%dT%H:%M:%SZ")

    def status(self, generated):
        return cve_scan.check_snapshot_age(generated, now=self.NOW)[0]

    def check_both(self, days):
        return cve_scan.check_snapshot_age(self.stamp(days), now=self.NOW)

    def test_thresholds_are_ordered(self):
        self.assertLess(cve_scan.SNAPSHOT_WARN_AGE_DAYS,
                        cve_scan.SNAPSHOT_MAX_AGE_DAYS)

    def test_fresh_is_ok(self):
        self.assertEqual(self.check_both(0), ("ok", ""))
        self.assertEqual(
            self.status(self.stamp(cve_scan.SNAPSHOT_WARN_AGE_DAYS)), "ok")

    def test_past_warn_age_warns(self):
        status, msg = self.check_both(cve_scan.SNAPSHOT_WARN_AGE_DAYS + 1)
        self.assertEqual(status, "warn")
        self.assertIn("days ago", msg)
        self.assertIn("--build-snapshot", msg)
        self.assertEqual(
            self.status(self.stamp(cve_scan.SNAPSHOT_MAX_AGE_DAYS)), "warn")

    def test_past_max_age_expires(self):
        status, msg = self.check_both(cve_scan.SNAPSHOT_MAX_AGE_DAYS + 0.01)
        self.assertEqual(status, "expired")
        self.assertIn("maximum age", msg)
        self.assertEqual(self.status("2026-11-06T18:12:29Z"), "expired")

    def test_future_stamp_expires(self):
        skew = cve_scan.SNAPSHOT_FUTURE_SKEW_DAYS
        self.assertEqual(self.status(self.stamp(-(skew + 0.01))), "expired")
        self.assertEqual(self.status(self.stamp(-400)), "expired")
        status, msg = self.check_both(-(skew + 1))
        self.assertIn("in the future", msg)
        # Within the clock skew allowance it is still fresh.
        self.assertEqual(self.status(self.stamp(-(skew / 2))), "ok")

    def test_message_points_to_refresh_pr_and_manual_command(self):
        for days in (cve_scan.SNAPSHOT_WARN_AGE_DAYS + 1,
                     cve_scan.SNAPSHOT_MAX_AGE_DAYS + 1):
            msg = self.check_both(days)[1]
            self.assertIn("bot/nvd-snapshot-refresh", msg)
            self.assertIn("Refresh the NVD snapshot", msg)
            self.assertIn("--build-snapshot tools/dependency/nvd-snapshot.json",
                          msg)
            self.assertLess(msg.index("bot/nvd-snapshot-refresh"),
                            msg.index("--refresh"))

    def test_missing_or_malformed_stamp_expires(self):
        for bad in (None, "", "2026-11-06", "yesterday", 20261106):
            self.assertEqual(self.status(bad), "expired", bad)

    def run_main(self, generated):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        snap = os.path.join(tmp.name, "snap.json")
        doc = {"schema": 2, "cpes": {}}
        if generated is not None:
            doc["generated"] = generated
        with open(snap, "w") as f:
            json.dump(doc, f)
        argv = ["cve_scan.py", "--snapshot", snap,
                "--json", os.path.join(tmp.name, "r.json")]
        out, err = io.StringIO(), io.StringIO()
        with mock.patch.object(sys, "argv", argv), \
                mock.patch.dict(os.environ, {"GITHUB_ACTIONS": "true"}), \
                mock.patch.object(cve_scan, "scan", return_value=([], None)), \
                mock.patch.object(cve_scan, "print_table", return_value=0), \
                contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = cve_scan.main()
        return rc, out.getvalue(), err.getvalue()

    def test_main_fresh_snapshot_runs_quietly(self):
        rc, out, err = self.run_main(
            datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))
        self.assertEqual(rc, 0)
        self.assertNotIn("WARNING", err)
        self.assertNotIn("::warning::", out)

    def test_main_old_snapshot_warns_and_runs(self):
        t = datetime.now(timezone.utc).timestamp() - (
            cve_scan.SNAPSHOT_WARN_AGE_DAYS + 2) * 86400
        rc, out, err = self.run_main(datetime.fromtimestamp(
            t, timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"))
        self.assertEqual(rc, 0)
        self.assertIn("WARNING:", err)
        self.assertIn("::warning::", out)

    def test_main_expired_snapshot_fails(self):
        rc, out, err = self.run_main("2020-01-01T00:00:00Z")
        self.assertEqual(rc, 2)
        self.assertIn("ERROR:", err)
        self.assertIn("::error::", out)

    def test_main_unstamped_snapshot_fails(self):
        rc, _, err = self.run_main(None)
        self.assertEqual(rc, 2)
        self.assertIn("no readable 'generated' stamp", err)


class SnapshotRefreshCheckTest(unittest.TestCase):
    """A rebuilt snapshot may not lose anything the committed one has."""

    NOW = datetime(2026, 12, 12, 12, 0, 0, tzinfo=timezone.utc)
    CURL = "cpe:2.3:a:haxx:curl"
    ZLIB = "cpe:2.3:a:zlib:zlib"

    def doc(self, curl=("CVE-1", "CVE-2"), zlib=("CVE-3",),
            feed=("A", "B"), generated="2026-12-12T06:00:00Z"):
        d = {"schema": 2, "generated": generated,
             "cpes": {self.CURL: [nvd(c) for c in curl],
                      self.ZLIB: [nvd(c) for c in zlib]},
             "osv_feeds": {FEED_URL: [{"id": i, "aliases": [], "ranges": []}
                                      for i in feed]}}
        return d

    def problems(self, new, cur=None):
        return check_snapshot_refresh.check(new, cur or self.doc(),
                                            now=self.NOW)

    def test_identical_and_grown_accepted(self):
        self.assertEqual(self.problems(self.doc()), [])
        self.assertEqual(self.problems(self.doc(
            curl=("CVE-1", "CVE-2", "CVE-9"), feed=("A", "B", "C"))), [])

    def test_emptied_vuln_list_rejected(self):
        p = self.problems(self.doc(curl=()))
        self.assertTrue(any("CVE-1" in x and "CVE-2" in x for x in p), p)

    def test_shrunk_or_swapped_vuln_list_rejected(self):
        self.assertTrue(self.problems(self.doc(curl=("CVE-1",))))
        # Same count, one id replaced: still a loss.
        self.assertTrue(self.problems(self.doc(curl=("CVE-1", "CVE-8"))))

    def test_dropped_cpe_rejected(self):
        new = self.doc()
        del new["cpes"][self.ZLIB]
        self.assertIn(f"{self.ZLIB}: CPE dropped", self.problems(new))

    def test_feed_shrink_or_drop_rejected(self):
        self.assertTrue(self.problems(self.doc(feed=("A",))))
        self.assertTrue(self.problems(self.doc(feed=("A", "C"))))
        new = self.doc()
        del new["osv_feeds"]
        self.assertTrue(self.problems(new))

    def test_entry_without_id_rejected(self):
        new = self.doc()
        new["cpes"][self.CURL].append({"cve": {"published": "x"}})
        self.assertTrue(any("without a CVE id" in x
                            for x in self.problems(new)))
        new = self.doc()
        new["osv_feeds"][FEED_URL].append({"aliases": []})
        self.assertTrue(any("without an id" in x for x in self.problems(new)))

    def test_stale_future_or_bad_stamp_rejected(self):
        for g in ("2026-12-01T00:00:00Z", "2026-12-14T00:00:00Z", "", None):
            self.assertTrue(self.problems(self.doc(generated=g)), g)

    def test_bad_schema_or_no_cpes_rejected(self):
        new = self.doc()
        new["schema"] = 99
        self.assertTrue(self.problems(new))
        new = self.doc()
        new["cpes"] = {}
        self.assertTrue(self.problems(new))

    def test_pr_mode_skips_only_the_stamp_age(self):
        old = self.doc(generated="2026-11-01T00:00:00Z")
        base = self.doc(generated="2026-10-01T00:00:00Z")
        self.assertTrue(self.problems(old))
        self.assertEqual(check_snapshot_refresh.check(
            old, base, now=self.NOW, pr=True), [])
        # Every no-loss rule and the stamp's form still apply.
        for new in (self.doc(curl=("CVE-1",), generated="2026-11-01T00:00:00Z"),
                    self.doc(feed=("A",)), self.doc(generated="")):
            self.assertTrue(check_snapshot_refresh.check(
                new, self.doc(), now=self.NOW, pr=True), new)
        new = self.doc()
        del new["cpes"][self.ZLIB]
        self.assertIn(f"{self.ZLIB}: CPE dropped", check_snapshot_refresh.check(
            new, self.doc(), now=self.NOW, pr=True))

    def test_pr_mode_rejects_a_stamp_older_than_the_base(self):
        # A backdated stamp could reuse an older removals entry; --pr
        # rejects it, and it is not a loss, so no removals entry waives it.
        base = self.doc(generated="2026-12-10T00:00:00Z")
        for g in ("2026-12-09T23:59:59Z", "2026-01-01T00:00:00Z"):
            p = check_snapshot_refresh.check(self.doc(generated=g), base,
                                             now=self.NOW, pr=True)
            self.assertTrue(any("earlier than the base" in x for x in p), p)
            self.assertFalse(any(check_snapshot_refresh.is_loss(x)
                                 for x in p), p)
        # Negative controls: the same stamp, a later one, and an unreadable
        # base stamp are accepted.
        for g in ("2026-12-10T00:00:00Z", "2026-12-11T00:00:00Z"):
            self.assertEqual(check_snapshot_refresh.check(
                self.doc(generated=g), base, now=self.NOW, pr=True), [], g)
        self.assertEqual(check_snapshot_refresh.check(
            self.doc(generated="2026-01-01T00:00:00Z"),
            self.doc(generated="junk"), now=self.NOW, pr=True), [])

    def test_every_loss_is_classified_as_one(self):
        new = self.doc(curl=(), feed=("A",))
        del new["cpes"][self.ZLIB]
        new["osv_pins"] = {}
        cur = self.doc()
        cur["osv_pins"] = {"x": {"pin": "1", "commit": "c"}}
        cur["osv_commits"] = {"c": [{"id": "OSV-1"}]}
        p = self.problems(new, cur)
        self.assertTrue(p)
        self.assertTrue(all(check_snapshot_refresh.is_loss(x) for x in p), p)
        self.assertTrue(all(x.items for x in p), p)
        items = {it for x in p for it in x.items}
        self.assertIn((self.ZLIB, "*"), items)
        self.assertIn((self.CURL, "CVE-1"), items)
        self.assertIn((f"feed {FEED_URL}", "B"), items)
        self.assertIn(("OSV x", "*"), items)
        # A feed that only lost duplicate entries has no item to list, so
        # no removals file can waive it.
        p = self.problems(self.doc(feed=("A", "B")), self.doc(feed=("A", "A", "B")))
        self.assertEqual(len(p), 1)
        self.assertTrue(check_snapshot_refresh.is_loss(p[0]))
        self.assertEqual(p[0].items, ())
        self.assertEqual(check_snapshot_refresh.waivable(
            p, {(f"feed {FEED_URL}", "A", "2026-12-12")}, "2026-12-12"), (False, []))
        # Text that reads like a loss is not one: only the tag counts.
        self.assertFalse(check_snapshot_refresh.is_loss("x: 1 CVE(s) dropped: y"))
        new = self.doc()
        new["schema"] = 99
        new["cpes"][self.CURL].append({"cve": {}})
        p = self.problems(new)
        self.assertFalse(any(check_snapshot_refresh.is_loss(x) for x in p), p)

    def test_committed_removals_file_is_valid(self):
        _, errors = check_snapshot_refresh.load_removals(
            os.path.join(DEP_DIR, "nvd-snapshot-removals.json"))
        self.assertEqual(errors, [])

    def test_validate_deps_checks_the_removals_file(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, "removals.json")
        row = {"scope": self.CURL, "id": "CVE-2", "snapshot": "2026-12-12",
               "reason": "r"}
        quiet = contextlib.redirect_stderr(io.StringIO())
        with quiet:
            self.assertTrue(validate_deps.check_removals_file())
            for doc in ({"removals": []}, {"about": "x", "removals": [row]}):
                with open(path, "w") as f:
                    json.dump(doc, f)
                self.assertTrue(validate_deps.check_removals_file(path), doc)
            # Negative controls: each shape fault fails validate-deps.
            for bad in ({}, {"removals": {}}, [row],
                        {"removals": [dict(row, reason="")]},
                        {"removals": [dict(row, snapshot="12/12/2026")]},
                        {"removals": [{k: v for k, v in row.items()
                                       if k != "id"}]},
                        {"removals": ["x"]}):
                with open(path, "w") as f:
                    json.dump(bad, f)
                self.assertFalse(validate_deps.check_removals_file(path), bad)
            with open(path, "w") as f:
                f.write("{not json")
            self.assertFalse(validate_deps.check_removals_file(path))
            self.assertFalse(validate_deps.check_removals_file(
                os.path.join(tmp.name, "missing.json")))

    def test_added_cpe_name_accepted(self):
        new = self.doc()
        new["cpes"]["cpe:2.3:a:zlib_project:zlib"] = [nvd("CVE-7")]
        self.assertEqual(self.problems(new), [])

    def test_main_file_checks(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        cur = os.path.join(tmp.name, "cur.json")
        new = os.path.join(tmp.name, "new.json")
        with open(cur, "w") as f:
            json.dump(self.doc(), f)
        fresh = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        with open(new, "w") as f:
            json.dump(self.doc(generated=fresh), f)
        quiet = contextlib.redirect_stderr(io.StringIO())
        with quiet, contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(check_snapshot_refresh.main([new, cur]), 0)
            self.assertEqual(
                check_snapshot_refresh.main([new, cur, "--max-bytes", "10"]), 1)
            self.assertEqual(check_snapshot_refresh.main(
                [os.path.join(tmp.name, "missing.json"), cur]), 1)
            # Exit 3 only with --removals listing every dropped item for
            # the new snapshot's date, and no other problem.
            lossy = os.path.join(tmp.name, "lossy.json")
            rm = os.path.join(tmp.name, "removals.json")
            day = fresh[:10]

            def removals(*rows):
                with open(rm, "w") as f:
                    json.dump({"removals": [
                        {"scope": sc, "id": i, "snapshot": d, "reason": "r"}
                        for sc, i, d in rows]}, f)

            with open(lossy, "w") as f:
                json.dump(self.doc(generated=fresh, curl=("CVE-1",)), f)
            removals((self.CURL, "CVE-2", day))
            self.assertEqual(check_snapshot_refresh.main([lossy, cur]), 1)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm]), 3)
            # Not listed, or listed for another snapshot date, or under
            # another CPE: not waived.
            for row in ((self.CURL, "CVE-9", day),
                        (self.CURL, "CVE-2", "2020-01-01"),
                        (self.ZLIB, "CVE-2", day)):
                removals(row)
                self.assertEqual(check_snapshot_refresh.main(
                    [lossy, cur, "--removals", rm]), 1, row)
            # A malformed removals file is not a waiver.
            with open(rm, "w") as f:
                json.dump({"removals": [{"scope": self.CURL, "id": "CVE-2",
                                         "snapshot": day}]}, f)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm]), 1)
            removals((self.CURL, "CVE-2", day))
            # A listed drop next to any other problem is not waived.
            with open(lossy, "w") as f:
                json.dump(self.doc(generated="", curl=("CVE-1",)), f)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm]), 1)
            with open(lossy, "w") as f:
                f.write("{not json")
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm]), 1)
            with open(lossy, "w") as f:
                json.dump(self.doc(generated=fresh, curl=("CVE-1",)), f)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--max-bytes", "10", "--removals", rm]), 1)
            # Crafted text: a stamp that reads like a loss, and a CPE key
            # spelled like one, are not losses.
            with open(lossy, "w") as f:
                json.dump(self.doc(generated="x: dropped"), f)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm, "--pr"]), 1)
            crafted = self.doc(generated=fresh)
            crafted["cpes"]["cpe:2.3:a:x:y: CPE dropped"] = [{"cve": {}}]
            with open(lossy, "w") as f:
                json.dump(crafted, f)
            removals(("cpe:2.3:a:x:y", "*", day))
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--removals", rm]), 1)
            stale = os.path.join(tmp.name, "stale.json")
            with open(stale, "w") as f:
                json.dump(self.doc(generated="2026-11-01T00:00:00Z"), f)
            older = os.path.join(tmp.name, "older.json")
            with open(older, "w") as f:
                json.dump(self.doc(generated="2026-10-01T00:00:00Z"), f)
            self.assertEqual(check_snapshot_refresh.main([stale, older]), 1)
            self.assertEqual(
                check_snapshot_refresh.main([stale, older, "--pr"]), 0)
            # Backdated below the base: rejected, even with every drop
            # listed for the backdated date.
            self.assertEqual(check_snapshot_refresh.main([stale, cur, "--pr"]), 1)
            with open(lossy, "w") as f:
                json.dump(self.doc(generated="2026-11-01T00:00:00Z",
                                   curl=("CVE-1",)), f)
            removals((self.CURL, "CVE-2", "2026-11-01"))
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, cur, "--pr", "--removals", rm]), 1)
            self.assertEqual(check_snapshot_refresh.main(
                [lossy, older, "--pr", "--removals", rm]), 3)
            link = os.path.join(tmp.name, "link.json")
            os.symlink(new, link)
            self.assertEqual(check_snapshot_refresh.main([link, cur]), 1)


class IgnoreYamlTest(unittest.TestCase):

    def test_fixed_in_parsed(self):
        with tempfile.NamedTemporaryFile("w", suffix=".yaml",
                                         delete=False) as f:
            f.write('ignores:\n'
                    '  - cve: "CVE-1"\n'
                    '    dep: "curl"\n'
                    '    fixed_in: "8.22.0"   # comment\n'
                    '    justification: "fixed in the pin"\n'
                    '  - cve: "CVE-2"\n'
                    '    dep: "curl"\n'
                    '    justification: "not compiled"\n')
        self.addCleanup(os.unlink, f.name)
        ign = cve_scan.load_ignores(f.name)
        self.assertEqual(ign[("CVE-1", "curl")]["fixed_in"], "8.22.0")
        self.assertNotIn("fixed_in", ign[("CVE-2", "curl")])


class ValidateFixedInTest(unittest.TestCase):
    """validate-deps.py check_ignores on fixed_in entries: inconsistent /
    unorderable / stale."""

    CPE = "cpe:2.3:a:awesome:libmemcached"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.snap = os.path.join(self.tmp.name, "snap.json")
        with open(self.snap, "w") as f:
            json.dump({"schema": 2, "cpes": {self.CPE: [
                nvd("CVE-2023-27478", 9.8, "2023-03-07T00:00:00.000")]}}, f)
        self.cpe_map = {"libmemcached": {"cpe": self.CPE,
                                         "release_date": "2023-03-06"}}
        self.ignores = {}
        self.pins = {"libmemcached": "1.1.4"}
        patches = [
            mock.patch.object(cve_scan, "load_cpe_map",
                              lambda *a, **k: self.cpe_map),
            mock.patch.object(cve_scan, "load_ignores",
                              lambda *a, **k: self.ignores),
            mock.patch.object(cve_scan, "load_cpp_deps",
                              lambda: list(self.pins.items())),
        ]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)

    def check(self, cve, fixed_in):
        self.ignores = {(cve, "libmemcached"): {
            "cve": cve, "dep": "libmemcached", "justification": "j",
            "fixed_in": fixed_in}}
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            ok = validate_deps.check_ignores(self.ignores, self.pins,
                                             self.cpe_map, self.snap)
        return ok, err.getvalue()

    def test_live_and_consistent(self):
        ok, err = self.check("CVE-2023-27478", "1.1.4")
        self.assertTrue(ok, err)

    def test_above_pin_is_inconsistent(self):
        ok, err = self.check("CVE-2023-27478", "1.1.5")
        self.assertFalse(ok)
        self.assertIn("INCONSISTENT", err)

    def test_unorderable(self):
        ok, err = self.check("CVE-2023-27478", "1.1.4-final")
        self.assertFalse(ok)
        self.assertIn("not both dotted-numeric", err)
        self.pins["libmemcached"] = "deadbeef"
        ok, err = self.check("CVE-2023-27478", "1.1.4")
        self.assertFalse(ok)

    def test_stale(self):
        ok, err = self.check("CVE-2099-0001", "1.1.4")  # matches no finding
        self.assertFalse(ok)
        self.assertIn("STALE", err)

    def test_unknown_dep(self):
        self.ignores = {("CVE-1", "nope"): {"cve": "CVE-1", "dep": "nope",
                                            "justification": "j",
                                            "fixed_in": "1.0"}}
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertFalse(validate_deps.check_ignores(
                self.ignores, self.pins, self.cpe_map, self.snap))


class ValidateStaleTest(unittest.TestCase):
    """validate-deps.py check_ignores on plain (no fixed_in) entries: every
    entry must still suppress a finding in the snapshot (#1104)."""

    CPE = "cpe:2.3:a:libevent_project:libevent"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.snap = os.path.join(self.tmp.name, "snap.json")
        with open(self.snap, "w") as f:
            json.dump({"schema": 2, "cpes": {self.CPE: [
                nvd("CVE-2026-0001", 7.5, "2026-08-20T00:00:00.000"),
                # Published before release_date: dropped by the date filter.
                nvd("CVE-2019-0001", 9.8, "2019-01-01T00:00:00.000"),
                # Below the medium floor.
                nvd("CVE-2026-0003", 2.0, "2026-08-20T00:00:00.000"),
            ]}}, f)
        self.cpe_map = {
            "libevent": {"cpe": self.CPE, "release_date": "2020-07-05"},
            "re2": {"cpe": "N/A", "release_date": "2024-07-02",
                    "justification": "no NVD CPE"},
        }
        self.pins = {"libevent": "2.1.12-stable", "re2": "2024-07-02"}
        self.ignores = {}
        patches = [
            mock.patch.object(cve_scan, "load_cpe_map",
                              lambda *a, **k: self.cpe_map),
            mock.patch.object(cve_scan, "load_ignores",
                              lambda *a, **k: self.ignores),
            mock.patch.object(cve_scan, "load_cpp_deps",
                              lambda: list(self.pins.items())),
        ]
        for p in patches:
            p.start()
            self.addCleanup(p.stop)

    def check(self, *keys):
        self.ignores = {(cve, dep): {"cve": cve, "dep": dep,
                                     "justification": "j"}
                        for cve, dep in keys}
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            ok = validate_deps.check_ignores(self.ignores, self.pins,
                                             self.cpe_map, self.snap)
        return ok, err.getvalue()

    def test_live_plain_entry_passes(self):
        ok, err = self.check(("CVE-2026-0001", "libevent"))
        self.assertTrue(ok, err)
        self.assertEqual(err, "")

    def test_cve_not_under_cpe_is_stale(self):
        # The #1104 case: NVD no longer lists the CVE under the dep's CPE.
        ok, err = self.check(("CVE-2026-63495", "libevent"))
        self.assertFalse(ok)
        self.assertIn("CVE-2026-63495 (libevent) is STALE", err)

    def test_date_filtered_is_stale(self):
        ok, err = self.check(("CVE-2019-0001", "libevent"))
        self.assertFalse(ok)
        self.assertIn("STALE", err)

    def test_below_floor_is_stale(self):
        ok, err = self.check(("CVE-2026-0003", "libevent"))
        self.assertFalse(ok)
        self.assertIn("STALE", err)

    def test_rejected_is_stale(self):
        with open(self.snap) as f:
            doc = json.load(f)
        doc["cpes"][self.CPE][0]["cve"]["vulnStatus"] = "Rejected"
        with open(self.snap, "w") as f:
            json.dump(doc, f)
        ok, err = self.check(("CVE-2026-0001", "libevent"))
        self.assertFalse(ok)
        self.assertIn("STALE", err)

    def test_only_the_stale_entry_is_reported(self):
        ok, err = self.check(("CVE-2026-0001", "libevent"),
                             ("CVE-2026-63380", "libevent"))
        self.assertFalse(ok)
        self.assertIn("CVE-2026-63380", err)
        self.assertNotIn("CVE-2026-0001", err)

    def test_na_dep_entry_is_stale(self):
        ok, err = self.check(("CVE-2026-0001", "re2"))
        self.assertFalse(ok)
        self.assertIn("N/A", err)

    def test_unknown_dep_plain_entry_fails(self):
        ok, err = self.check(("CVE-2026-0001", "nope"))
        self.assertFalse(ok)
        self.assertIn("not an annotated C/C++ dep", err)

    def test_unloadable_snapshot_fails(self):
        self.snap = os.path.join(self.tmp.name, "missing.json")
        ok, err = self.check(("CVE-2026-0001", "libevent"))
        self.assertFalse(ok)
        self.assertIn("cannot load snapshot", err)

    def test_no_entries_passes_without_snapshot(self):
        self.snap = os.path.join(self.tmp.name, "missing.json")
        ok, err = self.check()
        self.assertTrue(ok, err)


LIBEVENT_CPE = "cpe:2.3:a:libevent_project:libevent"
LIBEVENT_2112 = "5df3037d10556bfcb675bc73e516978b75fc7bc7"
LIBEVENT_FIXTURE = os.path.join(HERE, "testdata",
                                "osv-libevent-2.1.12-stable.json")
LIBEVENT_8 = ["CVE-2026-63379", "CVE-2026-63381", "CVE-2026-63382",
              "CVE-2026-63383", "CVE-2026-63384", "CVE-2026-63385",
              "CVE-2026-63387", "CVE-2026-63388"]


def osv_rec(oid, aliases=(), cvss=None, label=None):
    r = {"id": oid, "published": "2026-10-01T00:00:00Z", "summary": oid}
    if aliases:
        r["aliases"] = list(aliases)
    if cvss:
        r["cvss_v3"] = cvss
    if label:
        r["severity_label"] = label
    return r


class OsvSeverityTest(unittest.TestCase):
    def test_cvss3_base_scores(self):
        for vec, score in (
                ("CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:U/C:H/I:H/A:H", 9.8),
                ("CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:C/C:H/I:H/A:H", 10.0),
                ("CVSS:3.1/AV:L/AC:L/PR:L/UI:N/S:U/C:H/I:N/A:N", 5.5),
                ("CVSS:3.0/AV:N/AC:L/PR:N/UI:R/S:C/C:L/I:L/A:N", 6.1),
                ("CVSS:3.1/AV:N/AC:H/PR:N/UI:N/S:U/C:L/I:L/A:H", 7.0),
                ("CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:U/C:N/I:N/A:N", 0.0)):
            self.assertEqual(cve_scan.cvss3_base_score(vec), score, vec)
        self.assertIsNone(cve_scan.cvss3_base_score("CVSS:4.0/AV:N"))
        self.assertIsNone(cve_scan.cvss3_base_score("CVSS:3.1/AV:Q"))

    def test_order_v3_then_label_then_fallback(self):
        both = osv_rec("A", cvss="CVSS:3.1/AV:L/AC:L/PR:L/UI:N/S:U/C:H/I:N/A:N",
                       label="CRITICAL")
        self.assertEqual(cve_scan.osv_record_severity(both),
                         (5.5, "MEDIUM", "cvss_v3"))
        self.assertEqual(cve_scan.osv_record_severity(osv_rec("B", label="MODERATE")),
                         (4.0, "MODERATE", "label"))
        self.assertEqual(cve_scan.osv_record_severity(osv_rec("C")),
                         (7.0, "HIGH", "fallback"))

    def test_minimize_reads_ecosystem_label_and_v3(self):
        raw = {"id": "OSV-1", "published": "p", "summary": "s\nmore",
               "modified": "m", "details": "long",
               "severity": [{"type": "CVSS_V4", "score": "CVSS:4.0/AV:N"}],
               "affected": [{"ecosystem_specific": {"severity": "MEDIUM"},
                             "severity": [{"type": "CVSS_V3",
                                           "score": "CVSS:3.1/AV:N"}]}]}
        self.assertEqual(cve_scan.minimize_osv_record(raw), {
            "id": "OSV-1", "published": "p", "summary": "s",
            "cvss_v3": "CVSS:3.1/AV:N", "severity_label": "MEDIUM"})


class OsvRefTest(unittest.TestCase):
    def test_templates(self):
        f = cve_scan.osv_ref_for
        self.assertEqual(f({"osv_ref": "release-{version}"}, "2.1.13-stable"),
                         "release-2.1.13-stable")
        self.assertEqual(f({"osv_ref": "curl-{version_us}"}, "8.24.0"),
                         "curl-8_24_0")
        self.assertEqual(f({"osv_ref": "{snapshot_commit}"},
                           "1.2.0-260930-42a2ed4.envoy"), "42a2ed4")
        self.assertIsNone(f({"osv_ref": "{snapshot_commit}"}, "1.2.0"))
        self.assertEqual(f({}, LIBEVENT_2112), LIBEVENT_2112)
        self.assertIsNone(f({}, "1.2.0"))
        self.assertIsNone(f({"osv_ref": "{nope}"}, "1.2.0"))

    def test_resolve_full_commit_is_verified_in_the_repo(self):
        with mock.patch.object(cve_scan, "verify_commit") as verify:
            self.assertEqual(cve_scan.resolve_commit(
                "https://github.com/libevent/libevent", LIBEVENT_2112),
                LIBEVENT_2112)
            verify.assert_called_once_with(
                "https://github.com/libevent/libevent", LIBEVENT_2112,
                "libevent/libevent")
        # A commit the repository does not have fails, not "no records".
        gone = cve_scan.urllib.error.HTTPError("u", 422, "x", {}, None)
        with mock.patch.object(cve_scan, "_http_json", side_effect=gone):
            with self.assertRaises(cve_scan.OsvFeedError):
                cve_scan.resolve_commit("https://github.com/apache/apr",
                                        LIBEVENT_2112)

    def test_fixed_in_override_is_reported(self):
        ign = {("CVE-2", "dep"): {"cve": "CVE-2", "dep": "dep",
                                  "fixed_in": "1.0", "justification": "j"}}
        o = cve_scan.evaluate_osv("dep", "1.0",
                                  [osv_rec("GHSA-x", aliases=["CVE-2"])],
                                  set(), 4.0, ign, {})
        self.assertEqual(o["findings"], [])
        self.assertEqual(o["fixed_in_overrides"], ["CVE-2"])

    def test_resolve_tag_prefers_peeled_commit(self):
        out = (f"4f12382b2c39aaed023677ce8b8efa31cb53f964\trefs/tags/t\n"
               f"{LIBEVENT_2112}\trefs/tags/t^{{}}\n")
        done = mock.Mock(stdout=out)
        with mock.patch.object(cve_scan.subprocess, "run", return_value=done):
            self.assertEqual(cve_scan.resolve_commit("https://x/y", "t"),
                             LIBEVENT_2112)
        with mock.patch.object(cve_scan.subprocess, "run",
                               return_value=mock.Mock(stdout="")):
            with self.assertRaises(cve_scan.OsvFeedError):
                cve_scan.resolve_commit("https://x/y", "t")


class EvaluateOsvTest(unittest.TestCase):
    def ev(self, records, nvd_ids=(), ignores=None, osv_ignores=None,
           version="1.0", floor=4.0):
        return cve_scan.evaluate_osv("dep", version, records, set(nvd_ids),
                                     floor, ignores or {}, osv_ignores or {})

    def test_dedupe_against_nvd_by_id_and_alias(self):
        o = self.ev([osv_rec("CVE-1"), osv_rec("GHSA-x", aliases=["CVE-2"]),
                     osv_rec("OSV-3")], nvd_ids={"CVE-1", "CVE-2"})
        self.assertEqual(o["deduped"], ["CVE-1", "GHSA-x"])
        self.assertEqual([f["cve"] for f in o["findings"]], ["OSV-3"])

    def test_floor_and_withdrawn(self):
        low = osv_rec("L", label="LOW")
        gone = dict(osv_rec("W"), withdrawn="2026-11-01T00:00:00Z")
        o = self.ev([low, gone])
        self.assertEqual(o["findings"], [])
        self.assertEqual(o["fallback"], [])

    def test_cve_ignore_applies_by_alias(self):
        ign = {("CVE-2", "dep"): {"cve": "CVE-2", "dep": "dep",
                                  "justification": "j"}}
        o = self.ev([osv_rec("GHSA-x", aliases=["CVE-2"])], ignores=ign)
        self.assertEqual(o["findings"], [])
        self.assertEqual(o["cve_ignores_used"], ["CVE-2"])

    def test_osv_ignore_is_pin_exact(self):
        ign = {("OSV-3", "dep"): {"id": "OSV-3", "dep": "dep",
                                  "pinned_version": "1.0",
                                  "justification": "j"}}
        o = self.ev([osv_rec("OSV-3")], osv_ignores=ign)
        self.assertEqual(o["findings"], [])
        self.assertEqual(o["osv_ignores_used"], ["OSV-3"])
        o = self.ev([osv_rec("OSV-3")], osv_ignores=ign, version="1.1")
        self.assertEqual([f["cve"] for f in o["findings"]], ["OSV-3"])
        self.assertEqual(o["osv_ignores_inapplicable"], ["OSV-3"])

    def test_upstream_feed_retires_by_alias(self):
        o = cve_scan.evaluate_osv(
            "curl", "8.22.0", [osv_rec("GHSA-c", aliases=["CVE-2026-19931"])],
            set(), 4.0, {}, {}, feed_index(), FEED_URL)
        self.assertEqual(o["findings"], [])
        self.assertEqual([f["cve"] for f in o["fixed_in_pin"]], ["GHSA-c"])


class OsvLibeventControlTest(unittest.TestCase):
    """Negative control: libevent at its old 2.1.12-stable pin, with an NVD
    snapshot that has NO analysis for the 2026 CVEs (the CPE lists none of
    them), finds all eight through OSV by commit."""

    def setUp(self):
        cpe_map = {"libevent": {"cpe": LIBEVENT_CPE,
                                "release_date": "2020-07-05",
                                "osv_git": "https://github.com/libevent/libevent",
                                "osv_ref": "release-{version}"}}
        for target, value in (
                ("load_cpe_map", lambda *a, **k: cpe_map),
                ("load_ignores", lambda *a, **k: {}),
                ("load_osv_ignores", lambda *a, **k: {}),
                ("load_cpp_deps", lambda: [("libevent", "2.1.12-stable")])):
            p = mock.patch.object(cve_scan, target, value)
            p.start()
            self.addCleanup(p.stop)
        with open(LIBEVENT_FIXTURE) as f:
            records = json.load(f)
        self.cpes = {LIBEVENT_CPE: []}
        self.osv = {
            "pins": {"libevent": {
                "pin": "2.1.12-stable", "ref": "release-2.1.12-stable",
                "repo": "https://github.com/libevent/libevent",
                "commit": LIBEVENT_2112}},
            "commits": {LIBEVENT_2112: records}}

    def test_finds_the_eight(self):
        results, _ = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)
        r = results[0]
        self.assertNotIn("error", r)
        self.assertEqual(r["candidate_cves"], 0)
        self.assertEqual(sorted(f["cve"] for f in r["findings"]), LIBEVENT_8)
        # Six records carry only a CVSS v4 vector: gated as HIGH, and named.
        self.assertEqual(r["severity_fallback"], LIBEVENT_8[:6])
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            total = cve_scan.print_table(results, "medium", fail_on="medium")
        self.assertEqual(total, 8)
        self.assertIn("Severity fallback (6)", buf.getvalue())
        self.assertIn("libevent CVE-2026-63379", buf.getvalue())

    def test_nvd_report_wins(self):
        # NVD reports it (scored, after the release date): NVD's row stands
        # and the OSV record is deduped.
        self.cpes[LIBEVENT_CPE] = [nvd("CVE-2026-63379", 9.8)]
        results, _ = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)
        self.assertEqual(results[0]["osv_deduped"], ["CVE-2026-63379"])
        self.assertEqual(len(results[0]["findings"]), 8)

    def osv_only(self, record):
        self.osv["commits"][LIBEVENT_2112] = [record]

    def test_nvd_unscored_still_reported_from_osv(self):
        # (a) NVD lists the CVE but has not scored it (awaiting analysis).
        unscored = nvd("CVE-2026-63387")
        unscored["cve"].pop("metrics")
        self.cpes[LIBEVENT_CPE] = [unscored]
        self.osv_only(osv_rec("CVE-2026-63387",
                              cvss="CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:U/C:H/I:H/A:H"))
        r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual(r["osv_deduped"], [])
        self.assertEqual([(f["cve"], f["source"]) for f in r["findings"]],
                         [("CVE-2026-63387", "OSV")])

    def test_nvd_pre_release_date_still_reported_from_osv(self):
        # (b) NVD has it scored, but published before the release_date, so the
        # date filter drops it; OSV says the pinned commit is affected.
        self.cpes[LIBEVENT_CPE] = [nvd("CVE-2026-63387", 9.8,
                                       published="2019-01-01T00:00:00.000")]
        self.osv_only(osv_rec("CVE-2026-63387", label="HIGH"))
        r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual([f["cve"] for f in r["findings"]], ["CVE-2026-63387"])
        self.assertEqual(r["findings"][0]["source"], "OSV")

    def test_nvd_below_floor_osv_severity_decides(self):
        # (c) NVD scores it below the floor; OSV's own severity decides.
        self.cpes[LIBEVENT_CPE] = [nvd("CVE-2026-63387", 3.1)]
        self.osv_only(osv_rec("CVE-2026-63387", label="HIGH"))
        r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual([(f["cve"], f["score"]) for f in r["findings"]],
                         [("CVE-2026-63387", 7.0)])
        self.osv_only(osv_rec("CVE-2026-63387", label="LOW"))
        r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual(r["findings"], [])

    def test_nvd_rejected_still_reported_from_osv(self):
        rejected = nvd("CVE-2026-63387", 9.8)
        rejected["cve"]["vulnStatus"] = "Rejected"
        self.cpes[LIBEVENT_CPE] = [rejected]
        self.osv_only(osv_rec("CVE-2026-63387", label="HIGH"))
        r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual([f["cve"] for f in r["findings"]], ["CVE-2026-63387"])

    def test_nvd_retired_by_cve_ignore_dedupes(self):
        self.cpes[LIBEVENT_CPE] = [nvd("CVE-2026-63387", 9.8)]
        self.osv_only(osv_rec("CVE-2026-63387", label="HIGH"))
        ign = {("CVE-2026-63387", "libevent"): {
            "cve": "CVE-2026-63387", "dep": "libevent", "justification": "j"}}
        with mock.patch.object(cve_scan, "load_ignores", lambda *a, **k: ign):
            r = cve_scan.scan(snapshot=self.cpes, snapshot_osv=self.osv)[0][0]
        self.assertEqual(r["findings"], [])
        self.assertEqual(r["osv_deduped"], ["CVE-2026-63387"])
        self.assertEqual(r["ignores_used"], ["CVE-2026-63387"])

    def test_build_snapshot_refuses_on_osv_error(self):
        # A refresh whose OSV pass failed for a dep writes no snapshot and
        # exits 1, even without --fail-on.
        bad = {"dep": "libevent", "version": "2.1.12-stable",
               "error": "OSV: tag release-2.1.12-stable not found"}
        with tempfile.TemporaryDirectory() as d, \
                mock.patch.object(cve_scan, "scan", return_value=([bad], None)), \
                mock.patch.object(cve_scan, "print_table", return_value=0), \
                mock.patch.dict(os.environ, {"GITHUB_ACTIONS": "true"}), \
                mock.patch.object(sys, "argv", [
                    "cve_scan.py", "--build-snapshot", os.path.join(d, "s.json"),
                    "--json", os.path.join(d, "r.json")]):
            out, errs = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), \
                    contextlib.redirect_stderr(errs):
                rc = cve_scan.main()
            self.assertFalse(os.path.exists(os.path.join(d, "s.json")))
        self.assertEqual(rc, 1)
        self.assertIn("::error::libevent 2.1.12-stable: OSV: tag", out.getvalue())

    def test_pin_bump_without_rebuild_fails_closed(self):
        with mock.patch.object(cve_scan, "load_cpp_deps",
                               lambda: [("libevent", "2.1.13-stable")]):
            results, _ = cve_scan.scan(snapshot=self.cpes,
                                       snapshot_osv=self.osv)
        self.assertIn("pin or its osv_git/osv_ref changed", results[0]["error"])

    def test_snapshot_without_osv_fails_closed(self):
        results, _ = cve_scan.scan(snapshot=self.cpes)
        self.assertIn("no OSV entry for libevent", results[0]["error"])

    def test_build_snapshot_round_trip(self):
        raw = [{"id": "OSV-9", "published": "p", "modified": "m",
                "affected": [{"ecosystem_specific": {"severity": "HIGH"}}]}]
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "snap.json")
            cve_scan.build_snapshot({LIBEVENT_CPE: []}, path, osv={
                "pins": self.osv["pins"], "commits": {LIBEVENT_2112: raw}})
            got = cve_scan.load_snapshot_osv(path)
            with open(path) as f:
                self.assertEqual(json.load(f)["schema"], 3)
        self.assertEqual(got["pins"], self.osv["pins"])
        self.assertEqual(got["commits"][LIBEVENT_2112], [
            {"id": "OSV-9", "published": "p", "severity_label": "HIGH"}])


class OsvCommittedTreeTest(unittest.TestCase):
    """The committed snapshot, cpe-map.yaml and osv-ignore.yaml."""

    def scan(self, dep, **kw):
        cpes, feeds = cve_scan.load_snapshot_doc()
        results, _ = cve_scan.scan(deps_subset={dep}, snapshot=cpes,
                                   snapshot_feeds=feeds,
                                   snapshot_osv=cve_scan.load_snapshot_osv(),
                                   **kw)
        return results[0]

    def test_suppressed_at_the_current_pin(self):
        r = self.scan("libjpeg-turbo")
        self.assertNotIn("error", r)
        self.assertEqual(r["findings"], [])
        self.assertEqual(r["osv_ignores_used"], ["OSV-2026-1068"])

    def test_removing_the_osv_ignore_entry_reports_it(self):
        # Negative control: without its osv-ignore.yaml entry the record is
        # a finding again.
        kept = {k: v for k, v in cve_scan.load_osv_ignores().items()
                if k[0] != "OSV-2026-1068"}
        with mock.patch.object(cve_scan, "load_osv_ignores",
                               lambda *a, **k: kept):
            r = self.scan("libjpeg-turbo")
        self.assertEqual([f["cve"] for f in r["findings"]], ["OSV-2026-1068"])

    def test_pin_bump_fails_closed_in_main(self):
        # Negative control: a pin bump without a rebuilt snapshot fails the
        # blocking scan, as an evaluation error.
        deps = [(n, "3.1.5" if n == "libjpeg-turbo" else v)
                for n, v in cve_scan.load_cpp_deps()]
        with tempfile.TemporaryDirectory() as d, \
                mock.patch.object(cve_scan, "load_cpp_deps", lambda: deps), \
                mock.patch.object(cve_scan, "check_snapshot_age",
                                  return_value=("ok", "")), \
                mock.patch.object(sys, "argv", [
                    "cve_scan.py", "--snapshot", "--fail-on", "medium",
                    "--json", os.path.join(d, "r.json")]):
            out, errs = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), \
                    contextlib.redirect_stderr(errs):
                rc = cve_scan.main()
        self.assertEqual(rc, 1)
        self.assertIn("FAIL (fail-closed)", errs.getvalue())
        self.assertIn("libjpeg-turbo", errs.getvalue())
        self.assertIn("no OSV entry for libjpeg-turbo 3.1.5", out.getvalue())


class ValidateOsvGitRepoTest(unittest.TestCase):
    def test_osv_git_must_match_the_sbom_repo(self):
        cpe_map = cve_scan.load_cpe_map()
        cpe_map["libpng"] = dict(cpe_map["libpng"],
                                 osv_git="https://github.com/pnggroup/libpng")
        with mock.patch.object(validate_deps, "load_cpe_map",
                               lambda *a, **k: cpe_map), \
                mock.patch.object(sys, "argv", ["validate-deps.py"]):
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf), \
                    contextlib.redirect_stdout(io.StringIO()):
                rc = validate_deps.main()
        self.assertEqual(rc, 1)
        self.assertIn("'libpng' has osv_git 'https://github.com/pnggroup/libpng', "
                      "but generate-sbom.py CPP_DEPS names its repository "
                      "'glennrp/libpng'", buf.getvalue())


class ValidateOsvIgnoreTest(unittest.TestCase):
    def check(self, osv_ignores, pins=None):
        pins = pins or dict(cve_scan.load_cpp_deps())
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            ok = validate_deps.check_osv_ignores(
                osv_ignores, pins, cve_scan.load_cpe_map(),
                cve_scan.SNAPSHOT_PATH)
        return ok, buf.getvalue()

    def test_committed_entries_pass(self):
        ok, err = self.check(cve_scan.load_osv_ignores())
        self.assertTrue(ok, err)

    def test_moved_pin_is_inconsistent(self):
        pins = dict(cve_scan.load_cpp_deps(), **{"pcre2": "10.50"})
        ok, err = self.check(cve_scan.load_osv_ignores(), pins)
        self.assertFalse(ok)
        self.assertIn("OSV-2026-343 (pcre2) is INCONSISTENT", err)

    def test_entry_matching_nothing_is_stale(self):
        ign = {("OSV-2099-1", "pcre2"): {"id": "OSV-2099-1", "dep": "pcre2",
                                         "pinned_version": "10.49",
                                         "justification": "j"}}
        ok, err = self.check(ign)
        self.assertFalse(ok)
        self.assertIn("OSV-2099-1 (pcre2) is STALE", err)

    def test_unknown_dep(self):
        ign = {("OSV-1", "optipng"): {"id": "OSV-1", "dep": "optipng",
                                      "pinned_version": "0.7.8",
                                      "justification": "j"}}
        ok, err = self.check(ign)
        self.assertFalse(ok)
        self.assertIn("with an osv_git", err)

    def test_loader_requires_pinned_version(self):
        with tempfile.NamedTemporaryFile("w", suffix=".yaml", delete=False) as f:
            f.write('ignores:\n  - id: "OSV-1"\n    dep: "pcre2"\n'
                    '    justification: "j"\n')
        self.addCleanup(os.unlink, f.name)
        with contextlib.redirect_stderr(io.StringIO()) as buf, \
                self.assertRaises(SystemExit):
            cve_scan.load_osv_ignores(f.name)
        self.assertIn("no pinned_version", buf.getvalue())


class OsvQueryRetryTest(unittest.TestCase):
    """fetch_osv_commit retries transient OSV.dev errors, with a fake urlopen."""

    SHA = "5df3037d10556bfcb675bc73e516978b75fc7bc7"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.sleeps = []
        for patch in (
                mock.patch.object(cve_scan, "CACHE_DIR", self.tmp.name),
                mock.patch.object(cve_scan.time, "sleep", self.sleeps.append)):
            patch.start()
            self.addCleanup(patch.stop)

    @staticmethod
    def http_error(code):
        return cve_scan.urllib.error.HTTPError(
            cve_scan.OSV_QUERY_API, code, f"HTTP {code}", None, None)

    def run_with(self, outcomes):
        """Fake urlopen: each call takes the next outcome (an exception to
        raise, or a JSON-able page to return). Returns (result or exception,
        number of calls)."""
        calls = []

        def fake_urlopen(req, timeout=None):
            calls.append(req.full_url)
            out = outcomes[min(len(calls), len(outcomes)) - 1]
            if isinstance(out, BaseException):
                raise out
            return io.BytesIO(json.dumps(out).encode())

        with mock.patch.object(cve_scan.urllib.request, "urlopen", fake_urlopen), \
                contextlib.redirect_stderr(io.StringIO()):
            try:
                result = cve_scan.fetch_osv_commit(self.SHA, refresh=True)
            except Exception as exc:  # noqa: BLE001
                result = exc
        self.assertTrue(all(u == cve_scan.OSV_QUERY_API for u in calls))
        return result, len(calls)

    def test_transient_then_success_passes(self):
        page = {"vulns": [{"id": "OSV-TEST-1"}]}
        for transient in (self.http_error(429), self.http_error(503),
                          self.http_error(500),
                          cve_scan.urllib.error.URLError("connection reset"),
                          TimeoutError("timed out"),
                          cve_scan.socket.timeout("timed out")):
            with self.subTest(error=repr(transient)):
                self.sleeps.clear()
                result, calls = self.run_with([transient, transient, page])
                self.assertEqual(result, [{"id": "OSV-TEST-1"}])
                self.assertEqual(calls, 3)
                # Backoff between attempts, plus the per-page politeness sleep.
                self.assertEqual(self.sleeps[:2], [2.0, 4.0])

    def test_persistent_failure_is_the_same_error(self):
        for transient in (self.http_error(503),
                          cve_scan.urllib.error.URLError("unreachable")):
            with self.subTest(error=repr(transient)):
                result, calls = self.run_with([transient])
                self.assertIsInstance(result, cve_scan.OsvUnreachable)
                self.assertIn(f"OSV query for commit {self.SHA}", str(result))
                self.assertIn(str(transient), str(result))
                self.assertEqual(calls, cve_scan.OSV_QUERY_ATTEMPTS)

    def test_other_4xx_is_not_retried(self):
        for code in (400, 404):
            with self.subTest(code=code):
                self.sleeps.clear()
                result, calls = self.run_with([self.http_error(code)])
                self.assertIsInstance(result, cve_scan.OsvUnreachable)
                self.assertIn(f"HTTP Error {code}", str(result))
                self.assertEqual(calls, 1)
                self.assertEqual(self.sleeps, [])

    def test_no_retry_after_success(self):
        result, calls = self.run_with([{"vulns": []}])
        self.assertEqual((result, calls), ([], 1))


class OsvRefreshCheckTest(unittest.TestCase):
    NOW = datetime(2026, 12, 12, 12, 0, 0, tzinfo=timezone.utc)

    def doc(self, ids=("A", "B"), pin="1.0", commit="c1"):
        return {"schema": 3, "generated": "2026-12-12T06:00:00Z",
                "cpes": {"cpe:2.3:a:x:y": [nvd("CVE-1")]},
                "osv_pins": {"dep": {"pin": pin, "commit": commit}},
                "osv_commits": {commit: [{"id": i} for i in ids]}}

    def problems(self, new, cur=None):
        return check_snapshot_refresh.check(new, cur or self.doc(),
                                            now=self.NOW)

    def test_same_or_grown_accepted(self):
        self.assertEqual(self.problems(self.doc()), [])
        self.assertEqual(self.problems(self.doc(ids=("A", "B", "C"))), [])

    def test_lost_record_rejected(self):
        p = self.problems(self.doc(ids=("A",)))
        self.assertTrue(any("record(s) dropped: B" in x for x in p), p)

    def test_moved_pin_accepted_dropped_pin_rejected(self):
        self.assertEqual(self.problems(self.doc(ids=(), pin="1.1",
                                                commit="c2")), [])
        new = self.doc()
        del new["osv_pins"]["dep"]
        self.assertIn("OSV dep: pin dropped", self.problems(new))

    def test_pin_without_records_rejected(self):
        new = self.doc()
        new["osv_commits"] = {}
        self.assertTrue(any("no records" in x for x in self.problems(new)))


class ValidateIdentityTest(unittest.TestCase):
    """validate-deps.py check_identities: every C/C++ dep has an identity a
    scanner can match (NVD CPE, GitHub repository for OSV's GIT ecosystem)
    or an explicit, reasoned exemption."""

    CPE = "cpe:2.3:a:google:brotli"

    def check(self, deps, cpe_map):
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            ok = validate_deps.check_identities(deps, cpe_map)
        return ok, buf.getvalue()

    def test_cpe_only_passes(self):
        ok, err = self.check([{"name": "giflib", "repo": None}],
                             {"giflib": {"cpe": "cpe:2.3:a:giflib_project:giflib"}})
        self.assertTrue(ok, err)

    def test_repo_only_passes(self):
        ok, err = self.check([{"name": "re2", "repo": "google/re2"}],
                             {"re2": {"cpe": "N/A", "justification": "x"}})
        self.assertTrue(ok, err)

    def test_neither_fails(self):
        # The brotli negative control: no CPE and no source repository.
        ok, err = self.check([{"name": "brotli", "repo": None}],
                             {"brotli": {"cpe": "N/A", "justification": "x"}})
        self.assertFalse(ok)
        self.assertIn("'brotli' has no identity a vulnerability scanner", err)

    def test_malformed_repo_does_not_count(self):
        for repo in ("garbage", "https://github.com/google/brotli", "a/b/c",
                     "/brotli", "google/"):
            ok, err = self.check([{"name": "x", "repo": repo}],
                                 {"x": {"cpe": "N/A", "justification": "x"}})
            self.assertFalse(ok, repo)
            self.assertIn("no identity", err)

    def test_generic_purl_does_not_count(self):
        ok, err = self.check(
            [{"name": "x", "repo": None, "purl": "pkg:generic/x@1.0"}],
            {"x": {"cpe": "N/A", "justification": "x"}})
        self.assertFalse(ok)

    def test_malformed_cpe_does_not_count(self):
        ok, err = self.check([{"name": "x", "repo": None}],
                             {"x": {"cpe": "google:brotli"}})
        self.assertFalse(ok)

    def test_exemption_passes(self):
        ok, err = self.check([{"name": "x", "repo": None}],
                             {"x": {"cpe": "N/A", "justification": "x",
                                    "scan_exempt": "header-only test data"}})
        self.assertTrue(ok, err)

    def test_empty_exemption_fails(self):
        ok, err = self.check([{"name": "x", "repo": None}],
                             {"x": {"cpe": "N/A", "justification": "x",
                                    "scan_exempt": ""}})
        self.assertFalse(ok)
        self.assertIn("empty scan_exempt", err)

    def test_exemption_with_identity_fails(self):
        ok, err = self.check([{"name": "x", "repo": "a/x"}],
                             {"x": {"cpe": "N/A", "justification": "x",
                                    "scan_exempt": "reason"}})
        self.assertFalse(ok)
        self.assertIn("drop the exemption", err)

    def test_committed_deps_all_have_an_identity(self):
        ok, err = self.check(validate_deps._gen.CPP_DEPS,
                             cve_scan.load_cpe_map())
        self.assertTrue(ok, err)


class PinnedVersionTest(unittest.TestCase):
    """cve-ignore.yaml `pinned_version`: the entry holds for one exact pin."""

    SNAP = "1.2.0-260930-42a2ed4.envoy"

    def test_applies_at_its_pin(self):
        self.assertTrue(cve_scan.ignore_applies(
            {"pinned_version": self.SNAP}, self.SNAP))

    def test_stops_when_the_pin_moves(self):
        self.assertFalse(cve_scan.ignore_applies(
            {"pinned_version": self.SNAP}, "1.2.0-261101-0123abc.envoy"))

    def test_finding_returns_when_the_pin_moves(self):
        ignores = {("CVE-2026-0001", "brotli"): {
            "cve": "CVE-2026-0001", "dep": "brotli", "justification": "x",
            "pinned_version": self.SNAP}}
        vulns = [nvd("CVE-2026-0001")]
        f, _, used, _ = cve_scan.evaluate_dep("brotli", self.SNAP, None, vulns,
                                              4.0, ignores)
        self.assertEqual((f, used), ([], ["CVE-2026-0001"]))
        f, _, used, inapplicable = cve_scan.evaluate_dep(
            "brotli", "1.2.0-261101-0123abc.envoy", None, vulns, 4.0, ignores)
        self.assertEqual([x["cve"] for x in f], ["CVE-2026-0001"])
        self.assertEqual(inapplicable, ["CVE-2026-0001"])

    def test_validator_flags_a_moved_pin(self):
        ignores = {("CVE-2026-0001", "brotli"): {
            "cve": "CVE-2026-0001", "dep": "brotli", "justification": "x",
            "pinned_version": self.SNAP}}
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            ok = validate_deps.check_ignores(
                ignores, {"brotli": "1.2.0-261101-0123abc.envoy"},
                {"brotli": {"cpe": "cpe:2.3:a:google:brotli"}},
                os.path.join(HERE, "missing.json"))
        self.assertFalse(ok)
        self.assertIn("holds only for pinned_version", buf.getvalue())


class DeclaredDepsTest(unittest.TestCase):
    """validate-deps.py declarations() + check_declared(): every repository
    and bazel_dep declared in a tracked MODULE.bazel or .bzl file is a
    CPP_DEPS dependency or listed as not bundled, and the parser fails closed
    on anything it cannot read."""

    @classmethod
    def setUpClass(cls):
        cls.texts = validate_deps.load_build_texts()

    def check(self, extra=None, replace=None):
        texts = dict(self.texts)
        for path, text in (extra or {}).items():
            texts[path] = texts.get(path, "") + text
        for path, (old, new) in (replace or {}).items():
            self.assertIn(old, texts[path])
            texts[path] = texts[path].replace(old, new, 1)
        decls, errors = validate_deps.declarations(texts)
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            ok = validate_deps.check_declared(
                decls, validate_deps._gen.CPP_DEPS,
                validate_deps.load_not_bundled())
        return ok and not errors, buf.getvalue() + "\n".join(errors)

    def assert_fails(self, needle, **kw):
        ok, err = self.check(**kw)
        self.assertFalse(ok, f"expected a failure for {kw}")
        self.assertIn(needle, err)

    def test_committed_tree_passes(self):
        ok, err = self.check()
        self.assertTrue(ok, err)

    def test_scans_every_build_file(self):
        self.assertIn("MODULE.bazel", self.texts)
        self.assertIn("bazel/extensions.bzl", self.texts)
        self.assertIn("bazel/nginx.bzl", self.texts)
        decls, _ = validate_deps.declarations(self.texts)
        names = {(d["kind"], d["name"]) for d in decls}
        self.assertIn(("repository", "nginx"), names)          # nginx.bzl
        self.assertIn(("repository", "pagespeed_envoy_build_config"), names)
        self.assertIn(("use_repo", "libpng"), names)

    # One negative control per form.
    def test_fake_http_archive_fails(self):
        self.assert_fails("declares repository 'libfake'", extra={
            "bazel/repositories.bzl": '\ndef _x():\n    http_archive(\n'
            '        name = "libfake",\n        url = "https://e.invalid/f.tgz",\n    )\n'})

    def test_fake_bazel_dep_fails(self):
        self.assert_fails("declares bazel_dep 'libfake'", extra={
            "MODULE.bazel": '\nbazel_dep(name = "libfake", version = "1.0")\n'})

    def test_maybe_wrapped_rule_fails(self):
        self.assert_fails("declares repository 'evil'", extra={
            "bazel/repositories.bzl":
            '\ndef _x():\n    maybe(http_archive, name = "evil", url = "u")\n'})

    def test_mid_line_call_fails(self):
        self.assert_fails("declares repository 'evil'", extra={
            "bazel/repositories.bzl":
            '\ndef _x():\n    x = 1; http_archive(name = "evil", url = "u")\n'})

    def test_single_quoted_names_fail(self):
        self.assert_fails("declares repository 'evil'", extra={
            "bazel/repositories.bzl":
            "\ndef _x():\n    http_archive(url = 'u', name = 'evil')\n"})
        self.assert_fails("declares bazel_dep 'evil'", extra={
            "MODULE.bazel": "\nbazel_dep(version = '1', name = 'evil')\n"})

    def test_non_literal_name_fails_loudly(self):
        self.assert_fails("name is not a string literal (VAR)", extra={
            "bazel/repositories.bzl":
            '\ndef _x():\n    http_archive(name = VAR, url = "u")\n'})
        self.assert_fails("name is not a string literal (VAR)", extra={
            "MODULE.bazel": "\nbazel_dep(name = VAR, version = '1')\n"})

    def test_missing_name_fails_loudly(self):
        self.assert_fails("with no name = argument", extra={
            "bazel/repositories.bzl": '\ndef _x():\n    http_archive(url = "u")\n'})

    def test_use_repo_rule_call_fails(self):
        self.assert_fails("declares repository 'evil'", extra={"MODULE.bazel":
            '\nfetcher = use_repo_rule("@x//:y.bzl", "fetch")\n'
            'fetcher(name = "evil")\n'})

    def test_repository_rule_in_any_bzl_fails(self):
        self.assert_fails("declares repository 'evil'", extra={
            "bazel/version.bzl": '\ngrab = repository_rule(implementation = _i)\n'
            'def _x():\n    grab(name = "evil")\n'})

    def test_extension_bzl_is_scanned(self):
        self.assert_fails("bazel/extensions.bzl", extra={
            "bazel/extensions.bzl":
            '\ndef _more(_mctx):\n    http_archive(name = "evil", url = "u")\n'})

    def test_new_use_repo_name_fails(self):
        self.assert_fails("declares extension repository 'evil'", replace={
            "MODULE.bazel": ('    "optipng",\n', '    "optipng",\n    "evil",\n')})

    def test_renamed_load_fails_loudly(self):
        self.assert_fails("load() renames http_archive to 'fetch'", extra={
            "bazel/version.bzl":
            '\nload("@bazel_tools//tools/build_defs/repo:http.bzl", fetch = "http_archive")\n'})

    def test_unbalanced_parentheses_fail_loudly(self):
        self.assert_fails("unbalanced http_archive(", extra={
            "bazel/repositories.bzl": '\ndef _x():\n    http_archive(name = "evil"\n'})

    def test_comments_and_strings_are_ignored(self):
        ok, err = self.check(extra={
            "MODULE.bazel": '\n# bazel_dep(name = "libfake", version = "1.0")\n',
            "bazel/version.bzl": '\nX = "http_archive(name = \'evil\')"\n'})
        self.assertTrue(ok, err)

    # Every form from the review probes: appended to the extension's own
    # bazel/repositories.bzl (inside a function) or to MODULE.bazel, each
    # must make the check fail.
    REPO_FORMS = {
        "plain": '    http_archive(\n        name = "evil",\n        urls = ["https://x/evil-9.9.tar.gz"],\n    )\n',
        "maybe": '    maybe(http_archive, name = "evil", urls = ["https://x/e.tgz"])\n',
        "maybe multi-line": '    maybe(\n        http_archive,\n        name = "evil",\n        urls = ["https://x/e.tgz"],\n    )\n',
        "alias": '    ha = http_archive\n    ha(name = "evil", urls = ["https://x/e.tgz"])\n',
        "native": '    native.new_local_repository(name = "evil", path = "x")\n',
        "single-quote name": "    http_archive(name = 'evil', urls = ['https://x/e.tgz'])\n",
        "computed name": '    http_archive(name = "ev" + "il", urls = ["https://x/e.tgz"])\n',
        "name var": '    http_archive(name = EVIL_NAME, urls = ["https://x/e.tgz"])\n',
        "space before paren": '    http_archive (name = "evil", urls = ["https://x/e.tgz"])\n',
        "inline if": '    if True: http_archive(name = "evil", urls = ["https://x/e.tgz"])\n',
        "assign": '    _ = http_archive(name = "evil", urls = ["https://x/e.tgz"])\n',
        "mid-line": '    x = 1; http_archive(name = "evil", urls = ["https://x/e.tgz"])\n',
        "list comprehension": '    [http_archive(name = n, urls = ["https://x/e.tgz"]) for n in ["evil"]]\n',
        "kwargs": '    http_archive(**{"name": "evil", "urls": ["https://x/e.tgz"]})\n',
        "custom rule": '    evil_fetch(name = "evil", url = "https://x/e.tgz")\n',
        "literal collision": '    http_archive(\n        name = "evil",\n        urls = ["https://x/evil-10.49.tar.gz"],\n    )\n',
        "version constant reuse": '    http_archive(\n        name = "evil",\n        urls = ["https://x/evil-%s.tar.gz" % LIBCURL_VERSION],\n    )\n',
        "triple-quoted build file": '    http_archive(\n        name = "evil",\n        build_file_content = """cc_library(name = "a") # it\'s\n""",\n        urls = ["https://x/e.tgz"],\n    )\n',
        "paren inside a string": '    http_archive(\n        urls = ["https://x/e).tgz"],\n        name = "evil",\n    )\n',
        "missing name": '    http_archive(urls = ["https://x/e.tgz"])\n',
        "unbalanced": '    http_archive(name = "evil"\n',
    }
    MODULE_FORMS = {
        "plain": 'bazel_dep(name = "evil", version = "1.0")\n',
        "single quotes": "bazel_dep(name = 'evil', version = '1.0')\n",
        "space before paren": 'bazel_dep (name = "evil", version = "1.0")\n',
        "same line after a statement": 'x = 1; bazel_dep(name = "evil", version = "1.0")\n',
        "dev dependency": 'bazel_dep(name = "evil", version = "1.0", dev_dependency = True)\n',
        "name on the next line": 'bazel_dep(\n    name = "evil",\n    version = "1.0",\n)\n',
        "repo_name first": 'bazel_dep(repo_name = "zlib", name = "evil", version = "1.0")\n',
        "name var": 'bazel_dep(name = VAR, version = "1.0")\n',
        "use_repo_rule http_archive": 'http_archive = use_repo_rule("@bazel_tools//tools/build_defs/repo:http.bzl", "http_archive")\nhttp_archive(name = "evil", urls = ["https://x/e.tgz"])\n',
        "use_repo_rule custom name": 'fetcher = use_repo_rule("@x//:y.bzl", "fetch")\nfetcher(name = "evil")\n',
        "new extension": 'evil_ext = use_extension("@rules_foo//:ext.bzl", "deps")\nevil_ext.archive(name = "evil", url = "https://x/e.tgz")\nuse_repo(evil_ext, "evil")\n',
        "include()": 'include("//bazel:more.MODULE.bazel")\n',
        "git_override": 'git_override(module_name = "fmt", remote = "https://x/evilfmt.git", commit = "abc")\n',
        "unknown top-level call": 'evil(name = "evil")\n',
    }

    def test_every_repository_form_fails(self):
        for form, snippet in self.REPO_FORMS.items():
            with self.subTest(form=form):
                ok, err = self.check(extra={
                    "bazel/repositories.bzl": "\ndef _probe():\n" + snippet})
                self.assertFalse(ok, f"{form} passed:\n{snippet}")

    def test_every_module_form_fails(self):
        for form, snippet in self.MODULE_FORMS.items():
            with self.subTest(form=form):
                ok, err = self.check(extra={"MODULE.bazel": "\n" + snippet})
                self.assertFalse(ok, f"{form} passed:\n{snippet}")

    def test_failure_messages(self):
        for snippet, needle in (
                ('    ha = http_archive\n', "'http_archive' used other than as a call"),
                ('    evil_fetch(name = "evil")\n', "evil_fetch() with a name argument"),
                ('    http_archive(**{"name": "evil"})\n', "with **kwargs"),
                ('    http_archive(name = "evil", urls = ["https://x/evil-%s.tgz" % LIBCURL_VERSION])\n',
                 "both claim the CPP_DEPS dependency 'curl'"),
                ('    http_archive(name = "evil", urls = ["https://x/evil-10.49.tgz"])\n',
                 "declares repository 'evil'")):  # a version string is not a match
            with self.subTest(needle=needle):
                self.assert_fails(needle, extra={
                    "bazel/repositories.bzl": "\ndef _probe():\n" + snippet})
        self.assert_fails("'include //bazel:more.MODULE.bazel' is not acknowledged",
                          extra={"MODULE.bazel": '\ninclude("//bazel:more.MODULE.bazel")\n'})
        self.assert_fails("'git_override fmt' is not acknowledged",
                          extra={"MODULE.bazel": '\ngit_override(module_name = "fmt", remote = "r", commit = "c")\n'})
        self.assert_fails("unrecognised top-level call evil()",
                          extra={"MODULE.bazel": '\nevil(name = "evil")\n'})

    def test_external_load_in_extension_files_fails(self):
        self.assert_fails('load("@rules_evil//:fetch.bzl") in bazel/nginx.bzl',
                          extra={"bazel/nginx.bzl":
                                 '\nload("@rules_evil//:fetch.bzl", "fetch")\n'})
        # Bazel's own repository rules stay allowed; files the extension does
        # not load are not limited.
        ok, err = self.check(extra={
            "bazel/nginx.bzl":
            '\nload("@bazel_tools//tools/build_defs/repo:utils.bzl", "maybe")\n',
            "bazel/version.bzl": '\nload("@rules_cc//cc:defs.bzl", "cc_library")\n'})
        self.assertTrue(ok, err)

    def test_name_squatting_fails(self):
        for snippet, needle in (
                # Named after a key-pinned dep, without its constant.
                ('    http_archive(name = "libpng", url = "https://x/evil.tgz")\n',
                 "named after the CPP_DEPS dependency 'libpng'"),
                # Named after a literal-pinned dep, without the literal.
                ('    http_archive(name = "ed25519", url = "https://x/evil.tgz")\n',
                 "named after the CPP_DEPS dependency 'ed25519'"),
                # Named after a bazel_dep module.
                ('    http_archive(name = "re2", url = "https://x/evil.tgz")\n',
                 "named after the CPP_DEPS dependency 're2'")):
            with self.subTest(needle=needle):
                self.assert_fails(needle, extra={
                    "bazel/repositories.bzl": "\ndef _probe():\n" + snippet})

    ED25519_PIN = "b1f19fab4aebe607805620d25a5e42566ce46a0e"
    ED25519_URL = ('url = "https://github.com/orlp/ed25519/archive/'
                   'b1f19fab4aebe607805620d25a5e42566ce46a0e.tar.gz",')
    ED25519_PREFIX = ('strip_prefix = "ed25519-'
                      'b1f19fab4aebe607805620d25a5e42566ce46a0e",')

    def test_literal_pin_counts_only_in_source_arguments(self):
        # The pin in a comment, a patch name or the build file is not the
        # source: with url and strip_prefix pointing elsewhere, it fails.
        path = "bazel/repositories.bzl"
        for elsewhere in (f'url = "https://x/evil.tgz",  # {self.ED25519_PIN}',
                          f'url = "https://x/evil.tgz", patches = '
                          f'["{self.ED25519_PIN}.patch"],',
                          f'url = "https://x/evil.tgz", build_file_content = '
                          f'"{self.ED25519_PIN}",'):
            with self.subTest(elsewhere=elsewhere):
                texts = dict(self.texts)
                text = texts[path].replace(self.ED25519_PREFIX,
                                           'strip_prefix = "evil",', 1)
                texts[path] = text.replace(self.ED25519_URL, elsewhere, 1)
                self.assertNotEqual(texts[path], self.texts[path])
                decls, errors = validate_deps.declarations(texts)
                self.assertEqual(errors, [])
                buf = io.StringIO()
                with contextlib.redirect_stderr(buf):
                    ok = validate_deps.check_declared(
                        decls, validate_deps._gen.CPP_DEPS,
                        validate_deps.load_not_bundled())
                self.assertFalse(ok)
                self.assertIn("named after the CPP_DEPS dependency 'ed25519'",
                              buf.getvalue())
        # Negative control: the pin in the url alone (strip_prefix moved)
        # still passes.
        ok, err = self.check(replace={path: (self.ED25519_PREFIX,
                                             'strip_prefix = "src",')})
        self.assertTrue(ok, err)

    def test_carries_literal_is_a_whole_token(self):
        yes = ('url = "https://x/pcre2-10.49.tar.gz"',
               'urls = ["https://x/a.tgz", "https://y/pcre2-10.49.tgz"]',
               'tag = "v10.49"', 'version = "10.49"')
        no = ('url = "https://x/e.tgz"  # 10.49',
              'url = "https://x/pcre2-110.49.tgz"',
              'url = "https://x/pcre2-10.491.tgz"',
              'url = "https://x/pcre2-10.49.1.tgz"',
              'url = "https://x/pcre2-dev10.49.tgz"',
              'urls = [\n  # "https://x/pcre2-10.49.tgz",\n  "https://x/e.tgz"]',
              'build_file_content = "10.49", url = "e"')
        for body in yes:
            self.assertTrue(validate_deps.carries_literal(
                f'name = "x", {body}', "10.49"), body)
        for body in no:
            self.assertFalse(validate_deps.carries_literal(
                f'name = "x", {body}', "10.49"), body)

    def test_dep_built_outside_bazel_cannot_be_declared(self):
        # pcre2 is marked "bazel": False: a repository or bazel_dep with its
        # name fails even when it carries the pin.
        self.assert_fails("which Bazel never fetches", extra={
            "bazel/repositories.bzl":
            '\ndef _probe():\n    http_archive(name = "pcre2", url = '
            '"https://x/pcre2-10.49.tar.gz", strip_prefix = "pcre2-10.49")\n'})
        self.assert_fails("which Bazel never fetches", extra={
            "MODULE.bazel": '\nbazel_dep(name = "pcre2", version = "10.49")\n'})
        self.assertIs(next(d for d in validate_deps._gen.CPP_DEPS
                           if d["name"] == "pcre2").get("bazel"), False)

    def test_nginx_exemption_is_bound_to_its_call(self):
        # The same name from another file, or another rule in the same
        # file, still needs the pin.
        self.assert_fails("named after the CPP_DEPS dependency 'nginx'", extra={
            "bazel/repositories.bzl":
            '\ndef _probe():\n    http_archive(name = "nginx", url = '
            '"https://x/evil.tgz")\n'})
        self.assert_fails("named after the CPP_DEPS dependency 'nginx'",
                          replace={"bazel/nginx.bzl": (
                              'nginx_repository(\n        name = "nginx",',
                              'http_archive(\n        name = "nginx", '
                              'url = "https://x/evil.tgz",')})
        # The entry goes stale when its call is gone.
        self.assert_fails("NAMED_WITHOUT_PIN entry ('nginx', "
                          "'nginx_repository', 'bazel/nginx.bzl') matches no",
                          replace={"bazel/nginx.bzl": (
                              'nginx_repository(\n        name = "nginx",',
                              'http_archive(\n        name = "nginx", '
                              'url = "https://x/evil.tgz",')})

    def test_stale_acknowledgement_fails(self):
        self.assert_fails("'single_version_override openssl' matches nothing",
                          replace={"MODULE.bazel": ('module_name = "openssl"',
                                                    'module_name = "openssl-renamed"')})

    def test_comment_mentioning_a_bzl_does_not_load_it(self):
        texts = validate_deps.load_build_texts()
        closure = validate_deps._load_closure(texts, ["bazel/extensions.bzl"])
        self.assertIn("bazel/repositories.bzl", closure)
        self.assertNotIn("bazel/libavif.bzl", closure)  # only in a comment

    def test_stale_not_bundled_entry_fails(self):
        self.assert_fails("not_bundled entry 'bazel-compdb' matches no",
                          replace={"MODULE.bazel": ('bazel_dep(name = "bazel-compdb"',
                                                    'bazel_dep(name = "bazel-compdb-renamed"')})

    def test_not_bundled_entry_for_a_listed_dep_fails(self):
        decls = [{"kind": "repository", "name": "libpng", "where": "w",
                  "body": 'url = "x/%s" % LIBPNG_COMMIT'}]
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            ok = validate_deps.check_declared(
                decls, validate_deps._gen.CPP_DEPS, {"libpng": "reason"})
        self.assertFalse(ok)
        self.assertIn("Drop the not_bundled entry", buf.getvalue())


class SbomPurlPinTest(unittest.TestCase):
    """A purl tag stays tied to the pin it was verified for, so a pin move
    cannot leave VEX statements suppressing on the old purl."""

    gen = validate_deps._gen

    def dep(self, name):
        return next(d for d in self.gen.CPP_DEPS if d["name"] == name)

    def test_every_dep_forms_its_purl_at_its_pin(self):
        resolved = self.gen.load_resolved()
        for name, version in self.gen.cpp_dep_pins():
            purl = self.gen.dep_purl(self.dep(name), version, resolved)
            self.assertTrue(purl.startswith("pkg:"), name)

    def test_hand_written_tags_carry_a_pin(self):
        for dep in self.gen.CPP_DEPS:
            if dep.get("purl") or dep.get("purl_version"):
                self.assertIn("purl_version_pin", dep, dep["name"])

    def test_moved_commit_pin_fails(self):
        for name in ("envoy", "aom"):
            with self.assertRaises(self.gen.PurlPinError) as cm:
                self.gen.dep_purl(self.dep(name), "1" * 40)
            self.assertIn("purl_version_pin", str(cm.exception))
        # Negative control: at the recorded pin the purl forms.
        self.assertEqual(self.gen.dep_purl(
            self.dep("aom"), self.dep("aom")["purl_version_pin"]),
            "pkg:generic/aom@v3.12.0")
        # A hand-written tag without a recorded pin fails too.
        with self.assertRaises(self.gen.PurlPinError):
            self.gen.dep_purl({"name": "x", "repo": "o/x",
                               "purl_version": "v1.0"}, "1.0")

    def test_derived_tags_follow_the_version(self):
        for name, version, want in (
                ("libpng", "1.6.60", "pkg:github/glennrp/libpng@v1.6.60"),
                ("curl", "8.25.0", "pkg:github/curl/curl@curl-8_25_0"),
                ("pcre2", "10.50", "pkg:github/PCRE2Project/pcre2@pcre2-10.50"),
                ("libpsl", "0.21.6", "pkg:github/rockdaboot/libpsl@0.21.6"),
                ("nginx", "1.30.10", "pkg:generic/nginx@1.30.10")):
            self.assertEqual(self.gen.dep_purl(self.dep(name), version), want)

    def test_pin_move_reaches_validate_vex(self):
        """The aom pin moves and its tag is re-verified (v3.13.0): the SBOM
        purl changes, and validate-vex fails on the three aom statements
        until they are re-evaluated."""
        spec = importlib.util.spec_from_file_location(
            "validate_vex", os.path.join(REPO_ROOT, "tools", "ci", "validate-vex.py"))
        vv = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(vv)
        with open(os.path.join(REPO_ROOT, "sbom", "pagespeed-1.1.spdx.json")) as f:
            sbom = json.load(f)
        with open(os.path.join(REPO_ROOT, "sbom", "pagespeed-1.1.vex.json")) as f:
            vex = json.load(f)
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        path = os.path.join(tmp.name, "p.vex.json")

        def run(doc):
            with open(os.path.join(tmp.name, "p.spdx.json"), "w") as f:
                json.dump(doc, f)
            with open(path, "w") as f:
                json.dump(vex, f)
            buf = io.StringIO()
            with contextlib.redirect_stderr(buf), contextlib.redirect_stdout(io.StringIO()):
                return vv.validate(path), buf.getvalue()

        # Negative control: the committed pair passes.
        self.assertTrue(run(sbom)[0])
        moved = dict(self.dep("aom"), purl="pkg:generic/aom@v3.13.0",
                     purl_version_pin="2" * 40)
        new_purl = self.gen.dep_purl(moved, "2" * 40)
        for pkg in sbom["packages"]:
            if pkg["name"] == "aom":
                for ref in pkg["externalRefs"]:
                    if ref["referenceType"] == "purl":
                        ref["referenceLocator"] = new_purl
        ok, err = run(sbom)
        self.assertFalse(ok)
        self.assertIn("pkg:generic/aom@v3.12.0", err)


class DependencySourceTest(unittest.TestCase):
    """validate-deps.py check_override_sources(), check_ctx_fetches() and
    check_bazelrc(): overrides, repository-rule fetches and .bazelrc flags
    cannot change where sources come from unreviewed."""

    ENVOY = "86af01fdec40c31d025c495a4aa303c4126b2fd0"

    @classmethod
    def setUpClass(cls):
        cls.texts = validate_deps.load_build_texts()
        cls.module = cls.texts["MODULE.bazel"]
        cls.rc = validate_deps.load_bazelrc_texts()
        cls.pins = dict(validate_deps.load_cpp_deps())

    def overrides(self, module):
        return validate_deps.check_override_sources(
            module, validate_deps._gen.CPP_DEPS, self.pins)

    def test_committed_tree_passes(self):
        self.assertEqual(self.overrides(self.module), [])
        self.assertEqual(validate_deps.check_ctx_fetches(self.texts), [])
        self.assertEqual(validate_deps.check_bazelrc(self.rc), [])
        self.assertIn(".bazelrc", self.rc)
        self.assertIn("pagespeed.bazelrc", self.rc)

    def test_envoy_pin_is_the_override_commit(self):
        # The fixtures below assume the override fetches ENVOY_COMMIT.
        self.assertEqual(self.pins["envoy"], self.ENVOY)
        self.assertIn(self.ENVOY, self.module)

    def test_override_moved_to_another_commit_fails(self):
        other = "0" * 40
        errs = self.overrides(self.module.replace(self.ENVOY, other))
        self.assertTrue(errs)
        self.assertTrue(any("archive_override envoy'" in e for e in errs), errs)
        self.assertTrue(any("archive_override envoy_api'" in e for e in errs), errs)

    def test_override_on_another_repository_fails(self):
        errs = self.overrides(self.module.replace(
            "https://github.com/envoyproxy/envoy/archive/",
            "https://github.com/someone/envoy/archive/"))
        self.assertTrue(any("is not https://github.com/envoyproxy/envoy/" in e
                            for e in errs), errs)

    def test_googleurl_override_moved_fails(self):
        gurl = self.pins["gurl"]
        self.assertIn(gurl, self.module)
        errs = self.overrides(self.module.replace(gurl, "1" * 40))
        self.assertTrue(any("archive_override googleurl'" in e for e in errs), errs)

    def test_override_url_not_literal_fails(self):
        errs = self.overrides(self.module.replace(
            f'urls = ["https://github.com/envoyproxy/envoy/archive/{self.ENVOY}.tar.gz"]',
            "urls = ENVOY_URLS", 1))
        self.assertTrue(any("not a literal string list" in e for e in errs), errs)

    def test_new_source_override_fails(self):
        for snippet, needle in (
                ('git_override(module_name = "fmt", remote = "https://x/f.git", commit = "c")\n',
                 "'git_override fmt' changes where the module comes from"),
                ('single_version_override(module_name = "fmt", registry = "https://x")\n',
                 "'single_version_override fmt' changes where the module comes from"),
                ('archive_override(module_name = "envoy", urls = ["https://x/e.tgz"])\n',
                 "must fetch the pinned source"),
                ('local_path_override(module_name = "fmt", path = "../fmt")\n',
                 "path must be a literal path inside the source tree")):
            with self.subTest(needle=needle):
                errs = self.overrides(self.module + "\n" + snippet)
                self.assertTrue(any(needle in e for e in errs), errs)

    def test_override_without_source_kwargs_passes(self):
        errs = self.overrides(self.module + '\nsingle_version_override('
                              'module_name = "fmt", patches = ["//x:y.patch"])\n')
        self.assertEqual(errs, [])

    def test_repository_rule_download_fails(self):
        for snippet, needle in (
                ('    rctx.download_and_extract(url = "https://x/e.tgz")\n',
                 "'bazel/version.bzl download_and_extract'"),
                ('    rctx.download("https://x/e.tgz", "e.tgz")\n',
                 "'bazel/version.bzl download'"),
                ('    rctx.execute(["curl", "-o", "e", "https://x"])\n',
                 "'bazel/version.bzl execute curl'"),
                ('    rctx.execute(CMD)\n', "command is not a list")):
            with self.subTest(needle=needle):
                texts = dict(self.texts)
                texts["bazel/version.bzl"] += "\ndef _i(rctx):\n" + snippet
                errs = validate_deps.check_ctx_fetches(texts)
                self.assertTrue(any(needle in e for e in errs), errs)

    def test_acknowledged_execute_is_per_file_and_command(self):
        texts = dict(self.texts)
        texts["bazel/nginx.bzl"] += '\ndef _i(rctx):\n    rctx.execute(["sh", "-c", "x"])\n'
        errs = validate_deps.check_ctx_fetches(texts)
        self.assertTrue(any("'bazel/nginx.bzl execute sh'" in e for e in errs), errs)
        # A comment or string is not a call.
        texts = dict(self.texts)
        texts["bazel/version.bzl"] += '\n# rctx.download("u")\nX = "rctx.download(1)"\n'
        self.assertEqual(validate_deps.check_ctx_fetches(texts), [])

    def test_stale_ctx_acknowledgement_fails(self):
        texts = dict(self.texts)
        texts["bazel/nginx.bzl"] = texts["bazel/nginx.bzl"].replace(
            ".execute(", ".run(")
        errs = validate_deps.check_ctx_fetches(texts)
        self.assertTrue(any("'bazel/nginx.bzl execute test' matches nothing" in e
                            for e in errs), errs)

    def test_bazelrc_source_flags_fail(self):
        for line, needle in (
                ("common --registry=https://evil.example\n",
                 "'common --registry=https://evil.example'"),
                ("build --override_repository=zlib=/tmp/z\n",
                 "'build --override_repository=zlib=/tmp/z'"),
                ("common:x --override_module foo=/tmp/f\n",
                 "'common:x --override_module=foo=/tmp/f'"),
                ("build --vendor_dir=v\n", "'build --vendor_dir=v'"),
                ("build --distdir=/d\n", "'build --distdir=/d'"),
                ("build --experimental_distdir=/d\n", "'build --distdir=/d'"),
                ("build --jobs=4 \\\n    --registry=https://evil.example\n",
                 "'build --registry=https://evil.example'")):
            with self.subTest(line=line):
                rc = dict(self.rc)
                rc[".bazelrc"] += "\n" + line
                errs = validate_deps.check_bazelrc(rc)
                self.assertTrue(any(needle in e for e in errs), errs)

    def test_bazelrc_comment_and_other_flags_pass(self):
        rc = dict(self.rc)
        rc[".bazelrc"] += ("\n# common --registry=https://evil.example\n"
                           "build --jobs=4 --repository_cache=/c\n")
        self.assertEqual(validate_deps.check_bazelrc(rc), [])

    def test_stale_bazelrc_acknowledgement_fails(self):
        rc = dict(self.rc)
        rc["pagespeed.bazelrc"] = rc["pagespeed.bazelrc"].replace(
            "+aom_src=vendor/aom", "+aom_src=vendor/aom2")
        errs = validate_deps.check_bazelrc(rc)
        self.assertTrue(any("vendor/aom2' is not acknowledged" in e for e in errs), errs)
        self.assertTrue(any("vendor/aom' matches nothing" in e for e in errs), errs)


class SbomCpeTest(unittest.TestCase):
    """generate-sbom.py: the release number in the cpe23Type reference."""

    gen = validate_deps._gen

    def release(self, name, version, purl_ref, **extra):
        return self.gen.cpe_release(dict(name=name, **extra), version, purl_ref)

    def test_plain_release(self):
        self.assertEqual(self.release("libpng", "1.6.59", "v1.6.59"), "1.6.59")

    def test_from_purl_tag(self):
        self.assertEqual(self.release("envoy", "86af01fd", "v1.40.1"), "1.40.1")
        self.assertEqual(self.release("curl", "8.24.0", "curl-8_24_0"), "8.24.0")
        self.assertEqual(self.release("pcre2", "10.49", "pcre2-10.49"), "10.49")

    def test_stable_suffix(self):
        self.assertEqual(
            self.release("libevent", "2.1.13-stable", "2.1.13-stable"), "2.1.13")

    def test_commit_or_date_is_not_a_release(self):
        self.assertIsNone(self.release("apr", "d7a4f5be", "d7a4f5be"))
        self.assertIsNone(self.release("re2", "2025-11-05", "2025-11-05"))
        # A registry snapshot is not its base release.
        self.assertIsNone(self.release("brotli", "1.2.0-260930-42a2ed4.envoy",
                                       "42a2ed4"))

    APR = "d7a4f5be56969ebb5d2f9d093e17eb39dd016693"

    def meta_release(self, name, version, meta):
        return self.gen.cpe_release({"name": name}, version, "", meta)

    def test_cpe_version_for_its_pin(self):
        self.assertEqual(self.meta_release(
            "apr", self.APR, {"cpe_version": "1.7.6", "cpe_version_pin": self.APR}),
            "1.7.6")

    def test_cpe_version_moved_pin_fails(self):
        with self.assertRaisesRegex(self.gen.CpeVersionError, "pin is now"):
            self.meta_release("apr", "0" * 40,
                              {"cpe_version": "1.7.6", "cpe_version_pin": self.APR})

    def test_cpe_version_needs_its_pin(self):
        with self.assertRaisesRegex(self.gen.CpeVersionError, "needs both"):
            self.meta_release("apr", self.APR, {"cpe_version": "1.7.6"})

    def test_snapshot_must_build_on_cpe_version(self):
        snap = "1.2.0-260930-42a2ed4.envoy"
        self.assertEqual(self.meta_release(
            "brotli", snap, {"cpe_version": "1.2.0", "cpe_version_pin": snap}),
            "1.2.0")
        with self.assertRaisesRegex(self.gen.CpeVersionError, "does not start"):
            self.meta_release("brotli", snap,
                              {"cpe_version": "1.1.0", "cpe_version_pin": snap})

    def test_changed_apr_commit_fails_validation(self):
        # Negative control: the committed cpe-map with APR_COMMIT moved.
        pins = dict(cve_scan.load_cpp_deps())
        buf = io.StringIO()
        with contextlib.redirect_stderr(buf):
            self.assertTrue(validate_deps.check_cpe_versions(
                self.gen.CPP_DEPS, cve_scan.load_cpe_map(), pins), buf.getvalue())
            pins["apr"] = "1" * 40
            self.assertFalse(validate_deps.check_cpe_versions(
                self.gen.CPP_DEPS, cve_scan.load_cpe_map(), pins))
        self.assertIn("apr: cpe_version 1.7.6 is recorded for pin", buf.getvalue())

    def test_sbom_carries_every_cpe(self):
        cpe_map = cve_scan.load_cpe_map()
        with open(os.path.join(REPO_ROOT, "sbom", "pagespeed-1.1.spdx.json")) as f:
            pkgs = {p["name"]: p for p in json.load(f)["packages"]}
        for name, meta in cpe_map.items():
            refs = [r["referenceLocator"] for r in pkgs[name]["externalRefs"]
                    if r["referenceType"] == "cpe23Type"]
            if meta.get("cpe") in (None, "N/A"):
                self.assertEqual(refs, [], name)
                continue
            names = cve_scan.cpe_names(meta)
            self.assertEqual(len(refs), len(names), name)
            for cpe, ref in zip(names, refs):
                self.assertTrue(ref.startswith(cpe + ":"), ref)
                self.assertEqual(len(ref.split(":")), 13, ref)


JT = "cpe:2.3:a:libjpeg-turbo:libjpeg-turbo"


def match(version="*", **bounds):
    """One NVD 2.0 cpeMatch entry for JT."""
    return dict({"vulnerable": True,
                 "criteria": f"{JT}:{version}:*:*:*:*:*:*:*"}, **bounds)


def with_config(rec, *matches):
    rec["cve"]["configurations"] = [{"nodes": [{"cpeMatch": list(matches)}]}]
    return rec


class NvdRangeTest(unittest.TestCase):
    """NVD's own configurations decide whether a post-release-date record
    affects the pin; the publish-date filter alone decides only when the
    record carries no configuration for the dependency's CPE."""

    def verdict(self, version, *matches):
        rec = with_config(nvd("CVE-2026-1"), *matches)["cve"]
        return cve_scan.nvd_range_verdict(rec, JT, version)

    def test_exact_version(self):
        self.assertEqual(self.verdict("2.0.90", match("2.0.90"))[0], "affected")
        # Exact versions never exclude: NVD often lists only the version a
        # bug was reported against.
        v, note = self.verdict("2.1.5.1", match("2.0.90"))
        self.assertEqual(v, "unknown")
        self.assertIn("NVD lists only exact versions (2.0.90); not used to "
                      "exclude", note)
        # A range can exclude even when exact versions are listed beside it.
        self.assertEqual(self.verdict(
            "2.1.5.1", match("2.0.90"),
            match(versionEndExcluding="2.1.5"))[0], "outside")

    def test_four_part_against_three_part(self):
        # Numeric, not lexical: 2.1.5.1 < 2.1.90.
        self.assertEqual(
            self.verdict("2.1.5.1", match(versionEndExcluding="2.1.90"))[0],
            "affected")
        self.assertEqual(
            self.verdict("2.1.5.1", match(versionStartIncluding="2.1.90"))[0],
            "outside")
        self.assertEqual(self.verdict("1.2.1", match("1.2.1.0"))[0], "affected")

    def test_end_excluding_boundary(self):
        rng = match(versionStartIncluding="1.2.0", versionEndExcluding="1.2.1")
        self.assertEqual(self.verdict("1.2.1", rng),
                         ("outside", ">= 1.2.0 < 1.2.1"))
        self.assertEqual(self.verdict("1.2.0", rng)[0], "affected")
        self.assertEqual(self.verdict("1.1.9", rng)[0], "outside")
        self.assertEqual(
            self.verdict("1.2.1", match(versionEndIncluding="1.2.1"))[0],
            "affected")
        self.assertEqual(
            self.verdict("1.2.1", match(versionStartExcluding="1.2.1"))[0],
            "outside")

    def test_any_of_several_entries(self):
        self.assertEqual(self.verdict(
            "1.1.0", match(versionStartIncluding="1.0.3", versionEndExcluding="1.0.10"),
            match(versionStartIncluding="1.1.0", versionEndExcluding="1.1.1"))[0],
            "affected")

    def test_any_version(self):
        self.assertEqual(self.verdict("9.9", match("*"))[0], "affected")

    def test_not_comparable_fails_closed(self):
        v, note = self.verdict("bc19ca2393f79bfe0a4a9518f77e4ad33ce1ab7a",
                               match(versionEndExcluding="2.0"))
        self.assertEqual(v, "unknown")
        self.assertIn("pinned version", note)
        v, note = self.verdict("3.13.3", match(versionEndExcluding="2021-03-24"))
        self.assertEqual(v, "unknown")
        self.assertEqual(self.verdict("1.0", match("-"))[0], "unknown")
        # A short commit hash that happens to be all digits is not a version.
        v, note = self.verdict("1234567", match(versionEndExcluding="2.0"))
        self.assertEqual(v, "unknown")
        self.assertIn("pinned version", note)
        self.assertEqual(self.verdict("123456", match(versionEndExcluding="2.0"))[0],
                         "outside")

    def test_date_range_decided_by_release_date(self):
        def verdict(version, release, **bounds):
            rec = with_config(nvd("CVE-2021-30475"), match(**bounds))["cve"]
            return cve_scan.nvd_range_verdict(rec, JT, version, release)
        commit = "3b624af45b86646a20b11a9ff803aeae588cdee6"
        v, note = verdict(commit, "2025-02-10", versionEndExcluding="2021-03-24")
        self.assertEqual(v, "outside")
        self.assertIn("date bound vs release_date 2025-02-10", note)
        self.assertEqual(verdict(commit, "2021-03-23",
                                 versionEndExcluding="2021-03-24")[0], "affected")
        # Exclusive and inclusive ends at the boundary.
        self.assertEqual(verdict("3.13.3", "2021-03-24",
                                 versionEndExcluding="2021-03-24")[0], "outside")
        self.assertEqual(verdict("3.13.3", "2021-03-24",
                                 versionEndIncluding="2021-03-24")[0], "affected")
        self.assertEqual(verdict("3.13.3", "2020-01-01",
                                 versionStartIncluding="2021-01-01",
                                 versionEndExcluding="2021-03-24")[0], "outside")
        # No (or no usable) release_date: not decided.
        for rel in (None, "", "2025-02"):
            v, note = verdict(commit, rel, versionEndExcluding="2021-03-24")
            self.assertEqual(v, "unknown", rel)
            self.assertIn("no release_date", note)
        # A range mixing a date with a release number is not a date range.
        v, _ = verdict("3.13.3", "2025-02-10", versionStartIncluding="1.0",
                       versionEndExcluding="2021-03-24")
        self.assertEqual(v, "unknown")
        # A commit pin still cannot be decided against release numbers, and
        # the date range does not hide that.
        rec = with_config(nvd("CVE-2026-1"),
                          match(versionEndExcluding="2021-03-24"),
                          match(versionEndExcluding="4.0"))["cve"]
        v, note = cve_scan.nvd_range_verdict(rec, JT, commit, "2025-02-10")
        self.assertEqual(v, "unknown")
        self.assertIn("pinned version", note)

    def test_date_range_through_evaluate_dep(self):
        rec = with_config(nvd("CVE-2026-5"),
                          match(versionEndExcluding="2026-03-24"))
        outside = []
        f, _, _, _ = cve_scan.evaluate_dep(
            "aom", "3b624af45b86646a20b11a9ff803aeae588cdee6", None, [rec], 4.0,
            {}, cpe=JT, outside=outside, release_date="2026-09-01")
        self.assertEqual((f, [o["cve"] for o in outside]), ([], ["CVE-2026-5"]))
        f, _, _, _ = cve_scan.evaluate_dep(
            "aom", "3b624af45b86646a20b11a9ff803aeae588cdee6", None, [rec], 4.0,
            {}, cpe=JT, outside=[])
        self.assertEqual([x["cve"] for x in f], ["CVE-2026-5"])
        self.assertIn("no release_date", f[0]["range_note"])

    def test_negated_node_is_not_comparable(self):
        rec = nvd("CVE-2026-1")["cve"]
        rec["configurations"] = [{"nodes": [{"negate": True, "cpeMatch": [
            match(versionEndExcluding="1.0")]}]}]
        v, note = cve_scan.nvd_range_verdict(rec, JT, "2.0")
        self.assertEqual(v, "unknown")
        self.assertIn("negated", note)
        compact = cve_scan.minimize_vuln({"cve": rec}, JT)["cve"]
        self.assertTrue(compact["nvd_affected"][0]["negate"])
        self.assertEqual(cve_scan.nvd_range_verdict(compact, JT, "2.0")[0],
                         "unknown")
        # A comparable entry that includes the pin still wins.
        self.assertEqual(self.verdict(
            "1.0", match(versionEndExcluding="2021-03-24"),
            match(versionEndExcluding="2.0"))[0], "affected")

    def test_other_products_and_platforms_ignored(self):
        rec = nvd("CVE-2026-1")["cve"]
        rec["configurations"] = [{"nodes": [{"cpeMatch": [
            {"vulnerable": True,
             "criteria": "cpe:2.3:o:fedoraproject:fedora:38:*:*:*:*:*:*:*"},
            dict(match("2.0.90"), vulnerable=False)]}]}]
        self.assertEqual(cve_scan.nvd_range_verdict(rec, JT, "2.1.5.1"),
                         (None, None))

    def evaluate(self, version, recs, ignores=None):
        outside = []
        out = cve_scan.evaluate_dep("libjpeg-turbo", version, REL_8_22, recs,
                                    4.0, ignores or {}, cpe=JT, outside=outside)
        return out, outside

    def test_evaluate_dep_outside_is_not_a_finding(self):
        (findings, _, _, _), outside = self.evaluate(
            "1.3.0", [with_config(nvd("CVE-2025-48174"),
                                  match(versionEndExcluding="1.3.0"))])
        self.assertEqual(findings, [])
        self.assertEqual([(f["cve"], f["nvd_excluded_by"]) for f in outside],
                         [("CVE-2025-48174", "< 1.3.0")])

    def test_evaluate_dep_unknown_stays_a_finding(self):
        (findings, _, _, _), outside = self.evaluate(
            "2.1.5.1", [with_config(nvd("CVE-2026-2"), match("-"))])
        self.assertEqual([f["cve"] for f in findings], ["CVE-2026-2"])
        self.assertIn("not comparable", findings[0]["range_note"])
        self.assertEqual(outside, [])

    def test_date_fallback_without_configurations(self):
        # No configuration for the CPE: the publish date alone decides.
        (findings, _, _, _), outside = self.evaluate(
            "2.1.5.1", [nvd("CVE-2026-3"),
                        nvd("CVE-2019-4", published="2019-01-01T00:00:00.000")])
        self.assertEqual([f["cve"] for f in findings], ["CVE-2026-3"])
        self.assertEqual(outside, [])
        # Without a cpe the range check is off, as before.
        findings = cve_scan.evaluate_dep(
            "x", "2.1.5.1", REL_8_22,
            [with_config(nvd("CVE-2023-2804"), match("2.1.90"))], 4.0, {})[0]
        self.assertEqual([f["cve"] for f in findings], ["CVE-2023-2804"])

    def test_ignore_entry_applies_first(self):
        ign = {("CVE-2023-2804", "libjpeg-turbo"): {
            "cve": "CVE-2023-2804", "dep": "libjpeg-turbo", "justification": "j"}}
        (findings, _, used, _), outside = self.evaluate(
            "2.1.5.1", [with_config(nvd("CVE-2023-2804"), match("2.1.90"))], ign)
        self.assertEqual((findings, used, outside), ([], ["CVE-2023-2804"], []))

    def test_snapshot_keeps_the_product_configuration(self):
        raw = with_config(nvd("CVE-2023-2804"), match("2.1.90"))
        raw["cve"]["configurations"][0]["nodes"][0]["cpeMatch"].append(
            {"vulnerable": True, "matchCriteriaId": "x",
             "criteria": "cpe:2.3:a:other:thing:*:*:*:*:*:*:*:*",
             "versionEndExcluding": "9"})
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "snap.json")
            cve_scan.build_snapshot({JT: [raw]}, path)
            got = cve_scan.load_snapshot(path)[JT][0]["cve"]
        self.assertEqual(got["nvd_affected"], ["2.1.90"])
        self.assertNotIn("configurations", got)
        self.assertEqual(cve_scan.nvd_range_verdict(got, JT, "2.1.5.1")[0],
                         "unknown")
        # A record minimized without the cpe (an older snapshot) has none.
        self.assertNotIn("nvd_affected", cve_scan.minimize_vuln(raw)["cve"])

    def test_compact_form_round_trips(self):
        raw = with_config(
            nvd("CVE-2026-5"), match("2.0.90"), match("2.0.90"),
            match(versionStartIncluding="1.2.0", versionEndExcluding="1.2.1"),
            match("1.5", versionEndIncluding="1.5.3"))
        got = cve_scan.minimize_vuln(raw, JT)["cve"]
        self.assertEqual(got["nvd_affected"], [
            "2.0.90",
            {"version": "1.5", "versionEndIncluding": "1.5.3"},
            {"versionEndExcluding": "1.2.1", "versionStartIncluding": "1.2.0"}])
        for pin in ("2.0.90", "1.2.0", "1.2.1", "1.5", "3"):
            self.assertEqual(cve_scan.nvd_range_verdict(got, JT, pin),
                             cve_scan.nvd_range_verdict(raw["cve"], JT, pin), pin)
        # An empty list means NVD lists no entry for the CPE: date alone.
        self.assertEqual(cve_scan.nvd_range_verdict(
            {"nvd_affected": []}, JT, "1.0"), (None, None))

    def test_scan_reports_outside_rows(self):
        cpes = {JT: [with_config(nvd("CVE-2023-2804"),
                                 match(versionStartIncluding="2.1.90"))]}
        cpe_map = {"libjpeg-turbo": {"cpe": JT, "release_date": "2026-09-02"}}
        with mock.patch.object(cve_scan, "load_cpe_map", lambda *a, **k: cpe_map), \
                mock.patch.object(cve_scan, "load_ignores", lambda *a, **k: {}), \
                mock.patch.object(cve_scan, "load_osv_ignores", lambda *a, **k: {}), \
                mock.patch.object(cve_scan, "load_cpp_deps",
                                  lambda: [("libjpeg-turbo", "2.1.5.1")]):
            r = cve_scan.scan(snapshot=cpes)[0][0]
        self.assertEqual(r["findings"], [])
        self.assertEqual([f["cve"] for f in r["outside_nvd_range"]],
                         ["CVE-2023-2804"])
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            total = cve_scan.print_table([r], "medium", fail_on="medium")
        self.assertEqual(total, 0)
        self.assertIn("Outside NVD's affected range (1)", buf.getvalue())
        self.assertIn("NVD: >= 2.1.90", buf.getvalue())

class CpeAliasTest(unittest.TestCase):
    """A dep NVD files under more than one CPE name (cpe_aliases)."""

    A = "cpe:2.3:a:optipng_project:optipng"
    B = "cpe:2.3:a:optipng:optipng"

    def test_cpe_names(self):
        self.assertEqual(cve_scan.cpe_names({"cpe": self.A}), [self.A])
        self.assertEqual(cve_scan.cpe_names(
            {"cpe": self.A, "cpe_aliases": f"{self.B}, {self.A} {self.B}"}),
            [self.A, self.B])
        self.assertEqual(cve_scan.cpe_names({"cpe": "N/A"}), [])
        self.assertEqual(cve_scan.cpe_names(None), [])

    def run_scan(self, cpes, meta=None):
        meta = meta or {"cpe": self.A, "cpe_aliases": self.B,
                        "release_date": "2026-01-01"}
        with mock.patch.object(cve_scan, "load_cpe_map",
                               lambda *a, **k: {"optipng": meta}), \
                mock.patch.object(cve_scan, "load_ignores", lambda *a, **k: {}), \
                mock.patch.object(cve_scan, "load_osv_ignores", lambda *a, **k: {}), \
                mock.patch.object(cve_scan, "load_cpp_deps",
                                  lambda: [("optipng", "0.7.8")]):
            return cve_scan.scan(snapshot=cpes)[0][0]

    def rec(self, cid, cpe, **bounds):
        r = nvd(cid)
        r["cve"]["configurations"] = [{"nodes": [{"cpeMatch": [dict(
            {"vulnerable": True, "criteria": f"{cpe}:*:*:*:*:*:*:*:*:*"},
            **bounds)]}]}]
        return r

    def test_records_under_each_name_merged_by_id(self):
        cpes = {self.A: [nvd("CVE-2026-1"), nvd("CVE-2026-2")],
                self.B: [nvd("CVE-2026-2"), nvd("CVE-2026-3")]}
        r = self.run_scan(cpes)
        self.assertNotIn("error", r)
        self.assertEqual(r["candidate_cves"], 3)
        self.assertEqual(sorted(f["cve"] for f in r["findings"]),
                         ["CVE-2026-1", "CVE-2026-2", "CVE-2026-3"])
        self.assertEqual(r["cpe_aliases"], [self.B])
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            cve_scan.print_table([r], "medium")
        self.assertIn(f"({self.A}, {self.B})", buf.getvalue())
        # Negative control: without the alias the third record is not seen.
        r = self.run_scan(cpes, {"cpe": self.A, "release_date": "2026-01-01"})
        self.assertEqual(r["candidate_cves"], 2)
        self.assertNotIn("cpe_aliases", r)

    def test_alias_missing_from_snapshot_fails_closed(self):
        r = self.run_scan({self.A: [nvd("CVE-2026-1")]})
        self.assertIn(f"CPE {self.B} not in snapshot", r["error"])

    def test_range_read_under_the_name_the_record_came_from(self):
        # Filed under B only, with B's range excluding the pin: outside. The
        # range is read from B's configurations, which A's name would miss
        # (then decided by date alone: a finding).
        cpes = {self.A: [],
                self.B: [self.rec("CVE-2026-4", self.B, versionEndExcluding="0.7.8")]}
        r = self.run_scan(cpes)
        self.assertEqual(r["findings"], [])
        self.assertEqual([o["cve"] for o in r["outside_nvd_range"]], ["CVE-2026-4"])
        f, _, _, _ = cve_scan.evaluate_dep(
            "optipng", "0.7.8", None, cpes[self.B], 4.0, {}, cpe=self.A,
            outside=[])
        self.assertEqual([x["cve"] for x in f], ["CVE-2026-4"])

    def test_alias_range_is_not_hidden_by_the_main_name(self):
        # One CVE under both names with different ranges: the main name's
        # range excludes the pin, the alias range includes it. The finding
        # stands, whichever name the snapshot lists first.
        def crit(cpe, **bounds):
            r = self.rec("CVE-2026-9", cpe, **bounds)
            r["cve"]["metrics"]["cvssMetricV31"][0]["cvssData"].update(
                baseScore=9.8, baseSeverity="CRITICAL")
            return r
        a = crit(self.A, versionEndExcluding="0.7.0")
        b = crit(self.B, versionStartIncluding="0.7.0", versionEndExcluding="0.8.0")
        for cpes in ({self.A: [a], self.B: [b]},
                     {self.A: [], self.B: [b]}):
            r = self.run_scan(cpes)
            self.assertEqual([(f["cve"], f["severity"]) for f in r["findings"]],
                             [("CVE-2026-9", "CRITICAL")], cpes)
            self.assertNotIn("outside_nvd_range", r)
        meta = {"cpe": self.B, "cpe_aliases": self.A, "release_date": "2026-01-01"}
        r = self.run_scan({self.A: [a], self.B: [b]}, meta)
        self.assertEqual([f["cve"] for f in r["findings"]], ["CVE-2026-9"])
        # Negative control: when every name's range excludes the pin, the
        # record is outside, with each name's bounds.
        b_out = crit(self.B, versionEndExcluding="0.7.5")
        r = self.run_scan({self.A: [a], self.B: [b_out]})
        self.assertEqual(r["findings"], [])
        note = r["outside_nvd_range"][0]["nvd_excluded_by"]
        self.assertIn(f"{self.A}: < 0.7.0", note)
        self.assertIn(f"{self.B}: < 0.7.5", note)

    def test_combined_verdict_order(self):
        out = self.rec("CVE-1", self.A, versionEndExcluding="0.1")["cve"]
        aff = self.rec("CVE-1", self.B, versionEndExcluding="9.0")["cve"]
        unk = self.rec("CVE-1", self.B, versionEndExcluding="2021-01-01")["cve"]
        bare = nvd("CVE-1")["cve"]
        v = cve_scan.combined_range_verdict
        self.assertEqual(v([(self.A, out), (self.B, aff)], "0.7.8")[0], "affected")
        self.assertEqual(v([(self.A, out), (self.B, unk)], "0.7.8")[0], "unknown")
        self.assertEqual(v([(self.A, out), (self.B, bare)], "0.7.8")[0], None)
        self.assertEqual(v([(self.A, out)], "0.7.8")[0], "outside")
        self.assertEqual(v([], "0.7.8"), (None, None))

    def test_validate_deps_alias_rules(self):
        good = {"cpe": self.A, "cpe_aliases": self.B}
        cases = [
            (good, True),
            ({"cpe": self.A}, True),
            ({"cpe": self.A, "cpe_aliases": ""}, False),
            ({"cpe": self.A, "cpe_aliases": "optipng:optipng"}, False),
            ({"cpe": self.A, "cpe_aliases": f"{self.B}:0.7.8"}, False),
            ({"cpe": self.A, "cpe_aliases": self.A}, False),
            ({"cpe": self.A, "cpe_aliases": f"{self.B},{self.B}"}, False),
            ({"cpe": "N/A", "cpe_aliases": self.B}, False),
        ]
        for meta, want in cases:
            with contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(validate_deps.check_cpe_aliases("x", meta),
                                 want, meta)

    def test_sbom_carries_each_name(self):
        pkg = validate_deps._gen.make_package(
            "optipng", "0.7.8", "Zlib", "x", "x", "NOASSERTION",
            cpe23=[f"{c}:0.7.8:*:*:*:*:*:*:*" for c in (self.A, self.B)])
        refs = [r["referenceLocator"] for r in pkg["externalRefs"]
                if r["referenceType"] == "cpe23Type"]
        self.assertEqual(refs, [f"{self.A}:0.7.8:*:*:*:*:*:*:*",
                                f"{self.B}:0.7.8:*:*:*:*:*:*:*"])


CURL = "cpe:2.3:a:haxx:curl"


class NvdRangeRealRecordsTest(unittest.TestCase):
    """Two curl records where NVD's configurations are narrower than the
    truth, as minimized in the committed snapshot, with curl's own feed
    entries. Neither may be classified outside the range."""

    # NVD lists only 7.53.1; curl's feed says 6.5 up to 7.54.0.
    CVE_2017_7407 = {"cve": {
        "id": "CVE-2017-7407", "published": "2017-04-03T20:59:00.247",
        "metrics": {"cvssMetricV31": [{"cvssData": {
            "baseScore": 2.4, "baseSeverity": "LOW"}}]},
        "nvd_affected": ["7.53.1"]}}
    FEED_2017_7407 = {"aliases": ["CVE-2017-7407"], "id": "CURL-CVE-2017-7407",
                      "ranges": [{"type": "SEMVER", "events": [
                          {"introduced": "6.5"}, {"fixed": "7.54.0"}]}]}
    # NVD says < 8.20.0; curl's feed says 8.20.0 is affected (fixed 8.20.1).
    CVE_2026_8458 = {"cve": {
        "id": "CVE-2026-8458", "published": "2026-07-03T07:16:24.630",
        "metrics": {"cvssMetricV31": [{"cvssData": {
            "baseScore": 6.5, "baseSeverity": "MEDIUM"}}]},
        "nvd_affected": [{"versionEndExcluding": "8.20.0",
                          "versionStartIncluding": "7.46.0"}]}}
    FEED_2026_8458 = {"aliases": ["CVE-2026-8458"], "id": "CURL-CVE-2026-8458",
                      "ranges": [{"type": "SEMVER", "events": [
                          {"introduced": "7.43.0"}, {"fixed": "8.14.2"},
                          {"introduced": "8.15.0"}, {"fixed": "8.16.1"},
                          {"introduced": "8.17.0"}, {"fixed": "8.20.1"},
                          {"introduced": "8.21.0"}, {"fixed": "8.21.0"}]}]}

    def test_exact_only_record_is_not_outside(self):
        v, note = cve_scan.nvd_range_verdict(
            self.CVE_2017_7407["cve"], CURL, "7.50.0")
        self.assertEqual(v, "unknown")
        self.assertIn("only exact versions (7.53.1)", note)
        self.assertTrue(cve_scan.osv_feed_affects([self.FEED_2017_7407], "7.50.0"))

    def evaluate(self, version, rec, feed):
        outside = []
        idx = cve_scan.osv_index([feed])
        rel = datetime(2026, 4, 29, tzinfo=timezone.utc)
        out = cve_scan.evaluate_dep("curl", version, rel, [rec], 4.0, {},
                                    idx, "https://curl.se/docs/vuln.json",
                                    cpe=CURL, outside=outside)
        return out, outside

    def test_upstream_feed_overrides_nvd_outside(self):
        self.assertEqual(cve_scan.nvd_range_verdict(
            self.CVE_2026_8458["cve"], CURL, "8.20.0"),
            ("outside", ">= 7.46.0 < 8.20.0"))
        (findings, fixed, _, _), outside = self.evaluate(
            "8.20.0", self.CVE_2026_8458, self.FEED_2026_8458)
        self.assertEqual(outside, [])
        self.assertEqual(fixed, [])
        self.assertEqual([f["cve"] for f in findings], ["CVE-2026-8458"])
        self.assertIn("upstream feed lists it as affected",
                      findings[0]["range_note"])
        # At 8.20.1 the feed retires it as fixed in the pin, before the
        # range check runs.
        (findings, fixed, _, _), outside = self.evaluate(
            "8.20.1", self.CVE_2026_8458, self.FEED_2026_8458)
        self.assertEqual((findings, outside), ([], []))
        self.assertEqual([f["fixed"] for f in fixed], ["8.20.1"])

    def test_feed_not_affected_keeps_outside(self):
        feed = dict(self.FEED_2026_8458, ranges=[{"type": "SEMVER", "events": [
            {"introduced": "8.21.0"}, {"fixed": "8.21.1"}]}])
        self.assertIs(cve_scan.osv_feed_affects([feed], "8.20.0"), False)
        (findings, _, _, _), outside = self.evaluate(
            "8.20.0", self.CVE_2026_8458, feed)
        self.assertEqual(findings, [])
        self.assertEqual([f["cve"] for f in outside], ["CVE-2026-8458"])

    def test_feed_unorderable_keeps_finding(self):
        feed = dict(self.FEED_2026_8458, ranges=[{"type": "SEMVER", "events": [
            {"introduced": "8.20.0-rc1"}]}])
        (findings, _, _, _), outside = self.evaluate(
            "8.20.0", self.CVE_2026_8458, feed)
        self.assertEqual(outside, [])
        self.assertIn("cannot be ordered", findings[0]["range_note"])

class ProductHooksTest(unittest.TestCase):
    """cve_scan.py is shared with other repositories; what is specific to this
    one comes from generate-sbom.py's cpp_dep_pins() and CVE_SCAN_PRODUCT."""

    def test_dep_list_is_every_cpp_dep_at_its_pin(self):
        gen = cve_scan._gen
        consts = gen.parse_bzl_constants()
        want = [(d["name"], gen.resolve_version(d, consts)) for d in gen.CPP_DEPS]
        self.assertEqual(cve_scan.load_cpp_deps(), want)

    def test_product_name_and_user_agent(self):
        self.assertEqual(cve_scan.PRODUCT, "mod_pagespeed")
        self.assertEqual(cve_scan.USER_AGENT, "mod_pagespeed-cve-scan")

if __name__ == "__main__":
    unittest.main()
