#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Unit tests for tools/dependency/envoy_filter_deps.py (offline)."""

import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
sys.path.insert(0, os.path.join(REPO_ROOT, "tools", "dependency"))

import cve_scan  # noqa: E402
import envoy_filter_deps as efd  # noqa: E402

BCR = "https://bcr.bazel.build"
LOCK = {"registryFileHashes": {
    f"{BCR}/modules/c-ares/1.34.6/MODULE.bazel": "x",
    f"{BCR}/modules/c-ares/1.34.6/source.json": "x",
    f"{BCR}/modules/c-ares/1.30.0/MODULE.bazel": "x",  # not selected
    f"{BCR}/modules/fmt/12.2.0/source.json": "x",
    f"{BCR}/modules/odd/1.0/source.json": "x",
    f"{BCR}/modules/boringssl/0.1/source.json": "x",
}}
CPP_DEPS = [
    {"name": "boringssl", "version": {"key": "BORINGSSL_COMMIT"}},
    {"name": "libpng", "version": {"key": "LIBPNG_COMMIT"}},
]
LABELS = "\n".join([
    "//pagespeed/envoy:pagespeed_filter.so (1a2b)",
    "@@c-ares+//:ares (1a2b)",
    "@@c-ares+//:ares_headers (1a2b)",
    "@@fmt+//:fmt (1a2b)",
    "@@odd+//:odd (1a2b)",
    "@@boringssl+//:ssl (1a2b)",
    "@@+non_bcr_deps+libpng//:png (1a2b)",
    "@@envoy+//source/common:x (1a2b)",
    "@@envoy++envoy_repo_extension+envoy_repo//:y (1a2b)",
    "@@bazel_tools//tools/cpp:malloc (1a2b)",
])
SOURCES = {
    "c-ares": {"url": "https://github.com/c-ares/c-ares/releases/download/v1.34.6/c-ares-1.34.6.tar.gz"},
    "fmt": {"urls": ["https://github.com/fmtlib/fmt/archive/refs/tags/12.2.0.tar.gz"]},
    "odd": {"url": "https://example.com/odd-1.0.tar.gz"},
}
SHA = "a" * 40
RECORD = {"id": "CVE-2026-0001", "aliases": ["GHSA-xxxx"], "summary": "a | bug `x`",
          "severity": [{"type": "CVSS_V3",
                        "score": "CVSS:3.1/AV:N/AC:L/PR:N/UI:N/S:U/C:N/I:N/A:H"}]}


def fake_fetch(base, module, version):
    if module not in SOURCES:
        raise OSError("404")
    return SOURCES[module]


class EnvoyFilterDepsTest(unittest.TestCase):

    def report(self, osv=None, resolve=None):
        calls = []

        def _resolve(url, ref):
            calls.append((url, ref))
            return SHA

        return efd.build_report(
            LABELS, LOCK, CPP_DEPS, fetch=fake_fetch,
            resolve=resolve or _resolve,
            osv=osv or (lambda sha: [RECORD] if sha == SHA else [])), calls

    def rows(self, report):
        return {(r["module"], r["status"]): r for r in report["rows"]}

    def test_external_repos(self):
        repos = efd.external_repos(LABELS)
        self.assertIn("c-ares+", repos)
        self.assertIn("+non_bcr_deps+libpng", repos)
        self.assertNotIn("", repos)  # the main repository

    def test_selected_modules_only_with_source_json(self):
        mods = efd.selected_modules(LOCK)
        self.assertEqual(mods["c-ares"], [("1.34.6", BCR)])

    def test_github_source(self):
        self.assertEqual(efd.github_source(SOURCES["c-ares"]["url"]),
                         ("https://github.com/c-ares/c-ares", "v1.34.6"))
        self.assertEqual(efd.github_source(SOURCES["fmt"]["urls"][0]),
                         ("https://github.com/fmtlib/fmt", "12.2.0"))
        self.assertEqual(
            efd.github_source(f"https://github.com/o/r/archive/{SHA}.tar.gz"),
            ("https://github.com/o/r", SHA))
        self.assertIsNone(efd.github_source("https://example.com/x.tar.gz"))
        self.assertIsNone(efd.github_source(None))

    def test_classification_and_queries(self):
        report, calls = self.report()
        rows = self.rows(report)
        # Registry modules are resolved by tag and queried by commit.
        self.assertIn(("https://github.com/c-ares/c-ares", "v1.34.6"), calls)
        self.assertEqual(rows[("c-ares", "scanned")]["records"][0]["id"], "CVE-2026-0001")
        self.assertEqual(rows[("c-ares", "scanned")]["records"][0]["cves"], ["CVE-2026-0001"])
        self.assertEqual(rows[("c-ares", "scanned")]["records"][0]["severity"], "HIGH")
        # Listed dependencies are named, not queried again.
        self.assertIn(("boringssl", "listed"), rows)
        self.assertIn(("libpng", "listed"), rows)
        # Gaps are reported as not scanned, never as clean.
        self.assertIn("not a GitHub archive", rows[("odd", "not scanned")]["detail"])
        self.assertIn(("envoy", "not scanned"), rows)
        self.assertIn(("envoy++envoy_repo_extension+envoy_repo", "not scanned"), rows)
        self.assertNotIn("bazel_tools", {r["module"] for r in report["rows"]})
        # Two labels of one repository make one row.
        self.assertEqual(sum(1 for r in report["rows"] if r["module"] == "c-ares"), 1)

    def test_osv_failure_is_not_a_clean_row(self):
        def broken(sha):
            raise cve_scan.OsvUnreachable("timeout")
        report, _ = self.report(osv=broken)
        row = self.rows(report)[("c-ares", "not scanned")]
        self.assertIn("OSV query failed", row["detail"])
        self.assertEqual(row["records"], [])

    def test_unknown_tag_is_not_a_clean_row(self):
        def no_tag(url, ref):
            raise cve_scan.OsvFeedError(f"tag {ref} not found")
        report, _ = self.report(resolve=no_tag)
        self.assertIn(("fmt", "not scanned"), self.rows(report))

    def test_withdrawn_records_are_dropped(self):
        report, _ = self.report(osv=lambda sha: [dict(RECORD, withdrawn="2026-01-01")])
        self.assertEqual(self.rows(report)[("c-ares", "scanned")]["records"], [])

    def test_markdown_escapes_and_counts(self):
        report, _ = self.report()
        text = efd.markdown(report)
        self.assertIn("with records: 2", text)  # c-ares and fmt
        self.assertIn("| c-ares | 1.34.6 | CVE-2026-0001 |", text)
        self.assertIn("a / bug 'x'", text)  # no table or code-span breakage
        self.assertNotIn("`x`", text)
        self.assertIn("Not scanned", text)
        self.assertIn("never fails the job", text)

    def test_main_rejects_empty_labels(self):
        import tempfile
        with tempfile.NamedTemporaryFile("w", suffix=".txt", delete=False) as f:
            f.write("//pagespeed/envoy:pagespeed_filter.so (1a2b)\n")
        try:
            argv = sys.argv
            sys.argv = ["x", "--labels", f.name]
            self.assertEqual(efd.main(), 2)
        finally:
            sys.argv = argv
            os.unlink(f.name)

    def test_real_lock_parses(self):
        with open(efd.LOCK_PATH) as f:
            mods = efd.selected_modules(efd.json.load(f))
        self.assertIn("envoy", efd.listed_names(cve_scan._gen.CPP_DEPS))
        self.assertGreater(len(mods), 50)


if __name__ == "__main__":
    unittest.main()
