#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the HTML cache live runner core, against a fake provider.

No server runs. FakeProvider is an in-memory stand-in for a server port with
the HTML cache: it stores a cacheable HTML page, serves its Markdown copy
with the response header allowlist once the copy is ready, and answers 304
to the copy's entity tag. Its `defects` make it misbehave in one named way,
which is how these tests prove the runner notices.

Run with: python -m pytest -v test_daemon_html_conformance_core.py
"""

import copy
import ctypes
import gzip
import hashlib
import json
import re
import threading
from typing import Dict, List, Optional

import pytest

from pagespeed_test_framework import daemon_html_adversarial as adversarial
from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework.daemon_html_conformance import (
    ORIGIN_KEYS,
    HeaderLines,
    Provider,
    ProviderUnsupported,
    Response,
    StoredEntry,
)

CASES = conf.load_cases()
BODIES = CASES["bodies"]
ROWS = {r["id"]: r for r in conf.live_rows(CASES)}

MARKDOWN_ETAG = 'W/"psm-0123456789abcdef"'


class FakeClock:
    """A clock that moves only when the runner sleeps."""

    def __init__(self) -> None:
        self.now = 0.0
        self.slept: List[float] = []

    def sleep(self, s: float) -> None:
        self.slept.append(s)
        self.now += s

    def __call__(self) -> float:
        return self.now


class FakeProvider(Provider):
    port = "apache"

    def __init__(self, defects=(), port: str = "apache") -> None:
        self.port = port
        self.defects = set(defects)
        self.calls: List[str] = []

    # ---- Provider

    def setup(self, row_id: str, live: dict, bodies: Dict[str, str]):
        self.calls.append("setup")
        self.live = live
        self.mode = live["mode"]
        self.agent_optimize = live["agent_optimize"]
        origin = live["origin"]
        self.origin_status = origin["status"]
        self.origin_headers = [tuple(h) for h in origin["headers"]]
        self.origin_body = bodies[origin["body_ref"]]
        self.echo = origin.get("echo_conditionals", False)
        self.vhost_add = [tuple(h) for h in live.get("vhost", {}).get("header_add", [])]
        self.entries: Dict[str, StoredEntry] = {}
        self.markdown: Dict[str, str] = {}
        self.seen: List[HeaderLines] = []
        self.stats: Dict[str, int] = {}
        self.held: Optional[threading.Event] = None
        self.held_done: Optional[threading.Event] = None
        # Commits of answered requests not yet applied (late_commit).
        self.pending: List[str] = []
        self.paths: List[str] = []
        self.holding: List[tuple] = []
        self.ids: Dict[str, set] = {}
        applied = {"mode", "agent_optimize", "worker"}
        applied |= {f"origin.{k}" for k in ORIGIN_KEYS}
        applied |= {"header_add"}
        if "ignores_header_add" in self.defects:
            applied.discard("header_add")
            self.vhost_add = []
        return applied

    def teardown(self) -> None:
        self.calls.append("teardown")
        if self.held is not None:
            self.held.set()

    def _serving(self) -> bool:
        return self.mode == "serve-variants" and self.agent_optimize

    def request(self, method, path, host, headers, process=None) -> Response:
        # The runner passes the row's path and header lines verbatim.
        assert isinstance(path, str) and isinstance(headers, list), (path, headers)
        assert all(isinstance(h, tuple) and len(h) == 2 for h in headers), headers
        self.paths.append(path)
        self.calls.append(f"request {method} {path}")
        pid = {"a": "101", "b": "102"}.get(process, "100")
        if process == "b" and "same_process" in self.defects:
            pid = "101"
        if process is not None:
            self.ids.setdefault(process, set()).add(pid)
        accept = ", ".join(v for n, v in headers if n.lower() == "accept")
        inm = [v for n, v in headers if n.lower() == "if-none-match"]
        if self._serving() and "text/markdown" in accept and path in self.markdown:
            return self._markdown(method, path, inm)
        # To the origin, without this module's own entity tags.
        forwarded = [
            (n, v)
            for n, v in headers
            if not (n.lower() == "if-none-match" and ("psm-" in v or "psh-" in v))
        ]
        if "leak_conditionals" in self.defects:
            forwarded = list(headers)
        self.seen.append(forwarded)
        done = None
        if self.held is not None:
            held, self.held = self.held, None
            done = self.held_done
            if "never_holds" not in self.defects:
                self.holding.append((method, path))
            held.wait(timeout=30)
            if (method, path) in self.holding:
                self.holding.remove((method, path))
        lines = list(self.origin_headers) + list(self.vhost_add)
        if self._serving() and "no_vary_accept" not in self.defects:
            lines.append(("Vary", "Accept"))
        if "differential_extra" in self.defects and self.mode == "serve-variants":
            lines.append(("X-Extra", "1"))
        if (
            self.mode == "serve-variants"
            and method == "GET"
            and self.origin_status == 200
            and "never_stores" not in self.defects
        ):
            if "late_commit" in self.defects:
                self.pending.append(path)
            else:
                self._commit(path)
        body = b"" if method == "HEAD" else self.origin_body.encode()
        if "chunked_and_length" in self.defects:
            lines += [("Content-Length", str(len(body))), ("Transfer-Encoding", "chunked")]
        if done is not None:
            done.set()
        return Response(self.origin_status, lines, body)

    def _commit(self, path: str) -> None:
        self.entries[path] = StoredEntry(lifetime_s=300, sidecar=list(self.origin_headers))
        self.markdown[path] = BODIES["page_md"]
        self.stats["daemon_html_stored"] = self.stats.get("daemon_html_stored", 0) + 1

    def settle(self) -> None:
        self.calls.append("settle")
        for path in self.pending:
            self._commit(path)
        self.pending = []

    def _markdown(self, method, path, inm) -> Response:
        self.stats["daemon_markdown_served"] = self.stats.get("daemon_markdown_served", 0) + 1
        vary = [("Vary", "Accept, Accept-Encoding")]
        if "duplicate_vary" in self.defects:
            vary.append(("Vary", "Accept, Accept-Encoding"))
        if MARKDOWN_ETAG in inm:
            return Response(
                304,
                [("Date", "x"), ("ETag", MARKDOWN_ETAG), ("Cache-Control", "private")] + vary,
            )
        md = self.markdown[path].encode()
        lines = [
            ("Date", "x"),
            ("Content-Type", "text/markdown; charset=utf-8"),
            ("Content-Length", str(len(md))),
            ("Cache-Control", "private"),
        ] + vary + [
            ("X-Robots-Tag", "noindex"),
            ("Age", "0"),
            ("ETag", MARKDOWN_ETAG),
        ]
        if "extra_header" in self.defects:
            lines.append(("Strict-Transport-Security", "max-age=1"))
        return Response(200, lines, b"" if method == "HEAD" else md)

    def stored_entry(self, path, host) -> Optional[StoredEntry]:
        return self.entries.get(path)

    def counters(self) -> Dict[str, int]:
        return dict(self.stats)

    def origin_requests(self) -> List[HeaderLines]:
        return list(self.seen)

    def markdown_ready(self, path, host) -> bool:
        self.calls.append("markdown_ready")
        return path in self.markdown and "never_ready" not in self.defects

    def held_requests(self):
        return list(self.holding)

    def process_ids(self):
        out = {k: set(v) for k, v in self.ids.items()}
        if self.calls and any(c.startswith("purge") for c in self.calls):
            out["purge"] = {"102" if "purge_on_b" in self.defects else "100"}
        return out

    def purge_url(self, url, form) -> None:
        if "no_purge" in self.defects:
            raise ProviderUnsupported("this lane cannot purge")
        self.calls.append(f"purge_url {url} {form}")
        self.entries.clear()
        self.markdown.clear()

    def purge_global(self, via) -> None:
        self.calls.append(f"purge_global {via}")
        self.entries.clear()
        self.markdown.clear()

    def set_origin_body(self, body: str) -> None:
        self.origin_body = body

    def hold_origin(self) -> None:
        self.calls.append("hold_origin")
        self.held = threading.Event()
        self.held_done = threading.Event()
        self._release = self.held

    def release_origin(self) -> None:
        self.calls.append("release_origin")
        self._release.set()
        # The held response has been produced (and committed) on return.
        self.held_done.wait(timeout=30)

    def set_mode(self, mode: str) -> None:
        self.calls.append(f"set_mode {mode}")
        self.mode = mode


class StaleParentProvider(FakeProvider):
    """Stores the page but never derives its Markdown copy; the stored page
    goes stale `stale_after_s` into the runner's clock (None: never)."""

    def __init__(self, clock, stale_after_s: Optional[float], **kw) -> None:
        super().__init__(**kw)
        self.clock = clock
        self.stale_after_s = stale_after_s

    def markdown_ready(self, path, host) -> bool:
        self.calls.append("markdown_ready")
        return False

    def parent_stale(self, path, host) -> bool:
        return (self.stale_after_s is not None and path in self.entries
                and self.clock() >= self.stale_after_s)


def run(row: dict, provider: Optional[FakeProvider] = None, clock=None) -> List[str]:
    clock = clock or FakeClock()
    return conf.run_row(provider or FakeProvider(), row, BODIES, sleep=clock.sleep, clock=clock)


def synthetic(steps, mode="serve-variants", **live) -> dict:
    body = {
        "mode": mode,
        "agent_optimize": True,
        "origin": {
            "status": 200,
            "headers": [
                ["Content-Type", "text/html; charset=utf-8"],
                ["Cache-Control", "max-age=300"],
            ],
            "body_ref": "page",
        },
        "steps": steps,
    }
    body.update(live)
    return {"id": "synthetic", "runners": ["live"], "why": "test", "live": body}


GET_PAGE = {"method": "GET", "path": "/page", "headers": []}
WAIT_HELD = {"wait_origin_held": {"method": "GET", "path": "/page", "timeout_s": 5}}
GET_MD = {"method": "GET", "path": "/page", "headers": [["Accept", "text/markdown"]]}


class CachedHtmlProvider(FakeProvider):
    """Serves cached HTML as a port does: a stored page answers a request
    without a Markdown preference in serve-cached-html, with an Age line,
    through the rewriter (its header), counting daemon_html_served_html."""

    def __init__(self, defects=()) -> None:
        super().__init__(defects)
        self.log: List[str] = []
        self.pages: Dict[str, Response] = {}

    def _serving(self) -> bool:
        return self.mode in ("serve-variants", "serve-cached-html") and self.agent_optimize

    def request(self, method, path, host, headers, process=None) -> Response:
        accept = ", ".join(v for n, v in headers if n.lower() == "accept")
        if self.mode == "serve-cached-html" and "text/markdown" not in accept:
            page = self.pages.get(path)
            if page is not None:
                self.stats["daemon_html_served_html"] = (
                    self.stats.get("daemon_html_served_html", 0) + 1)
                body = page.body + (b"x" if "hit_body_differs" in self.defects else b"")
                lines = [(n, v) for n, v in page.headers
                         if n.lower() not in ("etag", "last-modified", "expires")]
                lines += [("Age", "7")]
                if "expires_recomputed" not in self.defects:
                    lines += [(n, v) for n, v in page.headers if n.lower() == "expires"]
                else:
                    lines += [("Expires", "later")]
                return Response(200, lines, b"" if method == "HEAD" else body)
        self.mode, mode = ("serve-variants" if self.mode == "serve-cached-html"
                           else self.mode), self.mode
        try:
            r = super().request(method, path, host, headers, process)
        finally:
            self.mode = mode
        r.headers.append(("X-Mod-Pagespeed", "1"))
        r.headers.append(("Expires", "soon"))
        if method == "GET" and self.mode == "serve-cached-html":
            self.pages[path] = Response(r.status, list(r.headers), r.body)
        return r

    def log_lines(self) -> List[str]:
        return list(self.log)


class TestServingCachedHtml:
    def _row(self, *steps):
        return synthetic(list(steps), mode="serve-cached-html")

    def test_a_hit_meets_every_expectation_of_the_storing_miss(self):
        row = self._row(
            {"request": GET_PAGE, "expect": {"stored": True, "rewriter_visible": True}},
            {"request": GET_PAGE, "expect": {
                "hit": True, "status_in": [200], "age_at_least": 7, "rewriter_visible": True,
                "body_equals_miss": True, "header_multiset_equals_miss": True,
                "expires_equals_storing_miss": True}})
        assert run(row, CachedHtmlProvider()) == []

    def test_a_miss_is_not_a_hit(self):
        row = self._row({"request": GET_PAGE, "expect": {"hit": True}})
        assert run(row, CachedHtmlProvider()) == [
            "synthetic step 0: no hit: daemon_html_served_html moved by 0 "
            "(moved: daemon_html_stored +1)"]

    def test_a_missed_hit_names_the_counters_that_moved(self):
        class Refusing(CachedHtmlProvider):
            """Finds no page, and counts why, as a port does."""

            def request(self, *args, **kwargs):
                self.pages.clear()
                for name in ("daemon_html_fallthrough_stale", "cache_hits"):
                    self.stats[name] = self.stats.get(name, 0) + 1
                return super().request(*args, **kwargs)

        row = self._row({"request": GET_PAGE, "expect": {"stored": True}},
                        {"request": GET_PAGE, "expect": {"hit": True}})
        assert run(row, Refusing()) == [
            "synthetic step 1: no hit: daemon_html_served_html moved by 0 "
            "(moved: daemon_html_fallthrough_stale +1, daemon_html_stored +1)"]

    def test_a_hit_where_none_is_expected_fails(self):
        row = self._row({"request": GET_PAGE, "expect": {"stored": True}},
                        {"request": GET_PAGE, "expect": {"hit": False}})
        assert run(row, CachedHtmlProvider()) == [
            "synthetic step 1: a hit: daemon_html_served_html moved by 1"]

    def test_a_body_or_expires_other_than_the_storing_miss_fails(self):
        row = self._row({"request": GET_PAGE, "expect": {"stored": True}},
                        {"request": GET_PAGE, "expect": {
                            "body_equals_miss": True, "expires_equals_storing_miss": True}})
        failures = run(row, CachedHtmlProvider({"hit_body_differs", "expires_recomputed"}))
        assert len(failures) == 2, failures
        assert "is not step 0's, the storing miss" in failures[0], failures
        assert "Expires ['later'], the storing miss (step 0) had ['soon']" in failures[1]

    def test_a_comparison_without_a_storing_miss_fails(self):
        row = self._row({"request": GET_PAGE, "expect": {"body_equals_miss": True}})
        assert run(row, CachedHtmlProvider()) == [
            "synthetic step 0: no earlier step stored the entry to compare with"]

    def test_age_and_status_in(self):
        row = self._row({"request": GET_PAGE, "expect": {"stored": True}},
                        {"request": GET_PAGE, "expect": {"age_at_least": 8, "status_in": [401]}})
        assert run(row, CachedHtmlProvider()) == [
            "synthetic step 1: status 200, expected one of [401]",
            "synthetic step 1: Age ['7'], expected one line of at least 8"]

    def test_log_count(self):
        provider = CachedHtmlProvider()
        provider.log = ["a RespectXForwardedProto b", "other"]
        row = self._row({"request": GET_PAGE, "expect": {
            "log_count": {"contains": "RespectXForwardedProto", "count": 1},
            "log_contains": ["other"]}})
        assert run(row, provider) == []
        row["live"]["steps"][0]["expect"]["log_count"]["count"] = 2
        assert run(row, provider) == [
            "synthetic step 0: 1 error log lines contain 'RespectXForwardedProto', expected 2"]

    def test_validation_of_the_new_keys(self):
        bad = self._row({"request": GET_PAGE, "expect": {
            "hit": 1, "status_in": [], "age_at_least": -1, "rewriter_visible": False,
            "log_count": {"contains": ""}, "body_cred_identity": "nobody"}})
        errors = conf.validate_row(bad, BODIES)
        assert len(errors) == 6, errors

    def test_the_breaker_ops_reach_the_provider(self):
        calls = []

        class P(CachedHtmlProvider):
            def plant_forbidden_line(self, present):
                calls.append(("plant", present))

            def rearm_breaker(self):
                calls.append(("rearm",))

            def protect(self, variant):
                calls.append(("protect", variant))

        row = self._row({"request": GET_PAGE, "pre": [
            {"plant_forbidden_line": {"present": True}}, {"rearm_breaker": {}},
            {"protect": {"variant": "require-ip"}}], "expect": {"status": 200}})
        assert run(row, P()) == []
        assert calls == [("plant", True), ("rearm",), ("protect", "require-ip")]


class TestLengthToClose:
    def _row(self):
        return synthetic([{"request": GET_PAGE,
                           "expect": {"status": 200, "length_matches_body": True}}])

    def test_every_byte_to_the_close_is_compared(self):
        class OverSend(FakeProvider):
            def request_to_close(self, method, path, host, headers):
                r = self.request(method, path, host, headers)
                return Response(r.status, r.headers + [("Content-Length", "3")],
                                r.body)

        failures = run(self._row(), OverSend())
        assert any("Content-Length" in f for f in failures), failures

    def test_a_provider_without_raw_transport_reads_as_before(self):
        class Plain(FakeProvider):
            def request(self, method, path, host, headers, process=None):
                r = super().request(method, path, host, headers, process)
                return Response(r.status, r.headers + [("Content-Length", str(len(r.body)))],
                                r.body)

        assert run(self._row(), Plain()) == []


class TestPending:
    def test_a_serve_row_runs_where_cached_html_is_served(self):
        row = {"id": "x", "runners": ["live"], "pending": conf.PENDING_SERVE, "live": {}}
        assert conf.CACHED_HTML_PORTS == frozenset(["apache", "nginx"])
        assert not conf.is_pending(row, "apache")
        assert not conf.is_pending(row, "nginx")
        assert conf.is_pending(row, "iis")
        assert conf.is_pending(row, None)

    def test_a_harness_row_is_pending_everywhere(self):
        row = {"id": "x", "runners": ["live"], "pending": conf.PENDING_HARNESS, "live": {}}
        assert all(conf.is_pending(row, p) for p in ("apache", "nginx", "iis", None))

    def test_every_marker_is_known(self):
        for r in CASES["rows"]:
            if "pending" in r:
                assert r["pending"] in conf.PENDING_MARKERS, r["id"]

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    def test_the_counts_on_a_lane_that_serves_cached_html(self, port):
        rows = conf.live_rows(CASES, port)
        pending = conf.pending_rows(CASES, port)
        assert len(rows) == conf.LIVE_ROWS_THAT_RUN_CACHED_HTML, conf.PIN_HELP
        assert len(pending) == conf.LIVE_ROWS_PENDING_CACHED_HTML, conf.PIN_HELP
        assert all(r["pending"] == conf.PENDING_HARNESS for r in pending)

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    def test_every_row_a_cached_html_lane_runs_uses_only_keys_the_runner_acts_on(self, port):
        for row in conf.live_rows(CASES, port):
            if port not in row.get("ports", [port]):
                continue
            assert conf.validate_row(row, BODIES) == [], row["id"]


class TestTheFile:
    def test_has_live_rows(self):
        assert len(ROWS) > 100

    def test_pending_rows_are_held_back_and_counted_apart(self):
        pending = conf.pending_rows(CASES)
        assert all("pending" in r for r in pending)
        assert not any("pending" in r for r in ROWS.values())
        ids = {r["id"] for r in pending}
        assert ids.isdisjoint(ROWS)
        live = [r for r in CASES["rows"] if "live" in r.get("runners", [])]
        assert len(ROWS) + len(pending) == len(live)
        assert len(ROWS) == conf.LIVE_ROWS_THAT_RUN, conf.PIN_HELP
        assert len(pending) == conf.LIVE_ROWS_PENDING, conf.PIN_HELP
        print(f"live rows: {len(ROWS)} run, {len(pending)} pending")

    def test_the_mode_audit_reruns_every_markdown_row_in_serve_cached_html(self):
        # Against the pins, never against a restated selection rule: a row
        # cannot leave the audit, or change how it is audited, unnoticed.
        audit = conf.mode_audit_rows(list(ROWS.values()))
        assert len(audit) == conf.MODE_AUDIT_ROWS, conf.PIN_HELP
        ids = "\n".join(sorted(r["id"] for r in audit))
        assert hashlib.sha256(ids.encode()).hexdigest() == conf.MODE_AUDIT_IDS_SHA256, conf.PIN_HELP
        assert not any("mode_audit_adjusted" in r for r in audit)
        by_source = {r["mode_audit"]: r for r in audit}
        for rid, copy_row in by_source.items():
            live = ROWS[rid]["live"]
            assert copy_row["live"]["mode"] == "serve-cached-html"
            assert copy_row["id"] == rid + "-in-serve-cached-html"
            assert copy_row["live"]["steps"] == live["steps"]
            assert live["mode"] == "serve-variants"  # the table is untouched
            assert conf.validate_row(copy_row, BODIES) == []

        # On a lane that serves cached HTML the same rows are audited, and
        # only the pinned copies have counts adjusted.
        for port in sorted(conf.CACHED_HTML_PORTS):
            cached = conf.mode_audit_rows(list(conf.live_rows(CASES, port)), port)
            assert len(cached) == conf.MODE_AUDIT_ROWS, port
            assert sorted(r["id"] for r in cached) == sorted(r["id"] for r in audit), port
            assert {r["id"] for r in cached if r.get("mode_audit_adjusted")} == \
                conf.MODE_AUDIT_ADJUSTED_CACHED_HTML, port
            assert all(conf.validate_row(r, BODIES) == [] for r in cached), port

        # The mode is one a row runs in now that a port serves cached HTML.
        plain = dict(next(iter(by_source.values())))
        plain.pop("mode_audit")
        assert conf.validate_row(plain, BODIES) == []

    def test_a_port_with_grace_under_serve_variants_runs_stale_parents_at_grace_0(self):
        # IIS answers a Markdown copy inside the grace window under
        # serve-variants as well: there the rows that expect HTML from a
        # page past its lifetime run with DaemonHtmlCacheGrace 0, and no
        # other row changes. The table itself is untouched.
        rows = list(ROWS.values())
        before = json.dumps(rows, sort_keys=True)
        out = conf.stale_parent_rows_at_grace_0(rows)
        assert json.dumps(rows, sort_keys=True) == before
        assert [r["id"] for r in out] == [r["id"] for r in rows]
        changed = set()
        for row, new in zip(rows, out):
            if new == row:
                continue
            changed.add(row["id"])
            want = copy.deepcopy(row)
            want["live"]["vhost"] = dict(row["live"].get("vhost", {}), grace_s=0)
            assert new == want, row["id"]
            assert conf.validate_row(new, BODIES) == [], row["id"]
        assert changed == set(conf.MODE_AUDIT_STALE_PARENT)
        # A row's own grace wins.
        own = copy.deepcopy(ROWS["live-parent-stale"])
        own["live"]["vhost"] = {"grace_s": 60}
        assert conf.stale_parent_rows_at_grace_0([own]) == [own]

    def test_the_mode_audit_sets_grace_0_on_stale_parent_copies_only(self):
        # The audit claims parity with serve-variants at grace 0 only where
        # the grace window could answer: a Markdown copy of a parent past its
        # lifetime. Those copies, and no other, run with DaemonHtmlCacheGrace
        # 0; every other copy keeps its row's own virtual host.
        audit = conf.mode_audit_rows(list(ROWS.values()))
        by_source = {r["mode_audit"]: r for r in audit}
        assert conf.MODE_AUDIT_STALE_PARENT <= set(by_source)
        for rid, copy_row in by_source.items():
            vhost = dict(ROWS[rid]["live"].get("vhost", {}))
            if rid in conf.MODE_AUDIT_STALE_PARENT:
                assert "grace_s" not in vhost, rid
                vhost["grace_s"] = 0
            assert copy_row["live"].get("vhost", {}) == vhost, rid

        # Every audited row whose origin sends max-age=N and that asks for a
        # Markdown copy more than N seconds after its last request without a
        # Markdown preference (which fetches and stores the page again) has
        # a stale parent, so the pin cannot miss one. A backstop only: the
        # pin is the source of truth, and this reads max-age alone.
        def stale_parent(live):
            ages = [int(m) for name, value in live.get("origin", {}).get("headers", [])
                    if name.lower() == "cache-control"
                    for m in re.findall(r"(?:^|[ ,])max-age=(\d+)", value)]
            if not ages:
                return False
            since = 0.0
            for step in live["steps"]:
                since += sum(op["sleep_s"]["s"] for op in step.get("pre") or []
                             if "sleep_s" in op)
                if "text/markdown" not in json.dumps(step["request"].get("headers", [])):
                    since = 0.0
                elif since > ages[0]:
                    return True
            return False

        found = {rid for rid in by_source if stale_parent(ROWS[rid]["live"])}
        assert found <= conf.MODE_AUDIT_STALE_PARENT, sorted(found)
        assert found == conf.MODE_AUDIT_STALE_PARENT - {"live-expires-not-lifetime-nginx"}
        # The one pinned row without a max-age stores its page with no
        # lifetime, so its parent is past its lifetime when the copy is asked.
        steps = ROWS["live-expires-not-lifetime-nginx"]["live"]["steps"]
        assert steps[0]["expect"]["stored_lifetime_s"] == 0

    def test_a_page_outlives_the_wait_for_its_markdown_copy(self):
        # On a busy host the copy can take seconds, and it is servable only
        # while its page is fresh. The rows only some ports run count too.
        waits, short = 0, []
        for row in CASES["rows"]:
            if "live" not in row:
                continue
            origin = row["live"].get("origin", {})
            for step in row["live"]["steps"]:
                if not any(op.get("wait_markdown", {}).get("expect_ready", True)
                           for op in step.get("pre") or [] if "wait_markdown" in op):
                    continue
                if origin.get("app"):
                    lines = [adversarial.app().SIMPLE.get(step["request"]["path"], ("",))[0]]
                else:
                    lines = [value for name, value in origin.get("headers", [])
                             if name.lower() == "cache-control"]
                ages = re.findall(r"(?:^|[ ,])max-age=(\d+)", ", ".join(lines))
                waits += bool(ages)
                short += [row["id"]] if ages and int(ages[0]) < 15 else []
        assert waits > 100
        assert short == []

    def test_every_live_row_uses_only_keys_the_runner_acts_on(self):
        errors = []
        for row in ROWS.values():
            errors += conf.validate_row(row, BODIES)
        assert errors == []

    def test_an_unknown_key_is_an_error_not_ignored(self):
        row = synthetic([{"request": GET_PAGE, "expect": {"status": 200, "colour": 1}}])
        assert run(row) == ["synthetic: unknown step 0 expect key colour"]


class TestRowsFromTheFile:
    @pytest.mark.parametrize(
        "row_id",
        [
            "live-inm-fresh-304",
            "live-head-markdown",
            "live-markdown-first-request-html-then-markdown",
            "live-kill-switch-off",
            "live-differential-agent-optimize-on",
        ],
    )
    def test_passes_on_a_well_behaved_provider(self, row_id):
        provider = FakeProvider()
        assert run(ROWS[row_id], provider) == []
        assert provider.calls[0] == "setup"
        assert provider.calls[-1] == "teardown"

    def test_the_304_is_asked_with_the_etag_of_the_last_markdown_200(self):
        provider = FakeProvider()
        assert run(ROWS["live-inm-fresh-304"], provider) == []
        # The 304 step got a 304, so the substituted tag reached the server.
        assert provider.stats["daemon_markdown_served"] == 2

    def test_a_duplicate_vary_line_fails_the_exact_count(self):
        failures = run(ROWS["live-inm-fresh-304"], FakeProvider({"duplicate_vary"}))
        assert any("2 Vary lines" in f for f in failures), failures

    def test_vary_lacks_fails_on_a_named_token_and_passes_without_one(self):
        row = synthetic([{"request": GET_PAGE, "expect": {"vary_lacks": ["accept"]}}])
        assert conf.validate_row(row, BODIES) == []
        failures = run(row, FakeProvider())
        assert any("Vary names accept" in f for f in failures), failures
        assert run(row, FakeProvider({"no_vary_accept"})) == []
        bad = synthetic([{"request": GET_PAGE, "expect": {"vary_lacks": ["a, b"]}}])
        assert any("vary_lacks" in e for e in conf.validate_row(bad, BODIES))

    def test_a_header_outside_the_allowlist_fails(self):
        failures = run(ROWS["live-head-markdown"], FakeProvider({"extra_header"}))
        assert any("Strict-Transport-Security" in f and "outside" in f for f in failures), failures

    def test_a_page_never_stored_fails(self):
        failures = run(ROWS["live-head-markdown"], FakeProvider({"never_stores"}))
        assert any("not stored" in f for f in failures), failures

    def test_a_copy_that_never_becomes_ready_fails_after_the_timeout(self):
        clock = FakeClock()
        failures = run(ROWS["live-head-markdown"], FakeProvider({"never_ready"}), clock)
        assert any("not servable within 30 s" in f for f in failures), failures
        assert clock.now >= 30

    def test_a_parent_gone_stale_fails_at_once_with_its_cause(self):
        clock = FakeClock()
        failures = run(ROWS["live-head-markdown"], StaleParentProvider(clock, stale_after_s=4), clock)
        assert any("the parent went stale before its Markdown copy was servable" in f
                   for f in failures), failures
        assert not any("not servable within" in f for f in failures), failures
        assert clock.now < 30

    def test_a_fresh_parent_whose_copy_never_comes_still_waits_out_the_timeout(self):
        clock = FakeClock()
        failures = run(ROWS["live-head-markdown"], StaleParentProvider(clock, stale_after_s=None),
                       clock)
        assert any("not servable within 30 s" in f for f in failures), failures
        assert not any("went stale" in f for f in failures), failures
        assert clock.now >= 30

    def test_a_differential_difference_fails(self):
        failures = run(ROWS["live-differential-agent-optimize-on"], FakeProvider({"differential_extra"}))
        assert any("headers differ" in f for f in failures), failures

    def test_the_differential_restores_the_rows_mode(self):
        provider = FakeProvider()
        assert run(ROWS["live-differential-agent-optimize-on"], provider) == []
        assert provider.calls[-2] == "set_mode serve-variants"


class TestSkips:
    def test_only_a_port_outside_the_rows_ports_skips(self):
        row = {"id": "r", "ports": ["nginx"]}
        assert conf.skip_reason(row, "apache") == "row r is for nginx, not apache"
        assert conf.skip_reason(row, "nginx") is None
        assert conf.skip_reason({"id": "r"}, "iis") is None

    def test_a_provider_that_cannot_do_a_step_fails_the_row(self):
        row = synthetic(
            [{"request": GET_PAGE, "pre": [{"purge_url": {"url": "/page", "form": "PURGE"}}],
              "expect": {"status": 200}}]
        )
        provider = FakeProvider({"no_purge"})
        failures = run(row, provider)
        assert failures == ["synthetic step 0: provider cannot run the step: this lane cannot purge"]
        assert provider.calls[-1] == "teardown"


class TestOps:
    def test_wait_markdown_expect_ready_false_fails_when_the_copy_is_ready(self):
        row = synthetic(
            [
                {"request": GET_PAGE, "expect": {"stored": True}},
                {"request": GET_MD, "pre": [{"wait_markdown": {"timeout_s": 5, "expect_ready": False}}],
                 "expect": {"status": 200}},
            ]
        )
        assert run(row) == ["synthetic step 1: the Markdown copy became servable"]

    def test_wait_markdown_expect_ready_false_ignores_a_stale_parent(self):
        clock = FakeClock()
        row = synthetic(
            [
                {"request": GET_PAGE, "expect": {"stored": True}},
                {"request": GET_MD, "pre": [{"wait_markdown": {"timeout_s": 5, "expect_ready": False}}],
                 "expect": {"status": 200}},
            ]
        )
        assert run(row, StaleParentProvider(clock, stale_after_s=0), clock) == []
        assert clock.now >= 5

    def test_wait_markdown_expect_ready_false_passes_when_it_stays_unready(self):
        clock = FakeClock()
        row = synthetic(
            [{"request": GET_MD, "pre": [{"wait_markdown": {"timeout_s": 5, "expect_ready": False}}],
              "expect": {"status": 200, "content_type": "text/html"}}]
        )
        assert run(row, FakeProvider(), clock) == []
        assert clock.now >= 5

    def test_sleep_goes_through_the_runners_clock(self):
        clock = FakeClock()
        row = synthetic([{"request": GET_PAGE, "pre": [{"sleep_s": {"s": 6}}], "expect": {"status": 200}}])
        assert run(row, FakeProvider(), clock) == []
        assert clock.slept == [6.0]

    def test_a_background_step_is_checked_after_the_next_step(self):
        row = synthetic(
            [
                {"request": GET_PAGE, "pre": [{"hold_origin": {}}], "background": True,
                 "expect": {"status": 200, "content_type": "text/html"}},
                {"request": GET_PAGE, "pre": [WAIT_HELD, {"release_origin": {}}], "expect": {"status": 200}},
            ]
        )
        provider = FakeProvider()
        assert run(row, provider) == []
        assert provider.calls.index("hold_origin") < provider.calls.index("release_origin")

    def test_a_failing_background_step_is_reported_with_its_own_index(self):
        row = synthetic(
            [
                {"request": GET_PAGE, "pre": [{"hold_origin": {}}], "background": True,
                 "expect": {"status": 500}},
                {"request": GET_PAGE, "pre": [WAIT_HELD, {"release_origin": {}}], "expect": {"status": 200}},
            ]
        )
        assert run(row) == ["synthetic step 0: status 200, expected 500"]

    def test_counter_delta(self):
        row = synthetic(
            [
                {"request": GET_PAGE, "expect": {"stored": True}},
                {"request": GET_MD, "expect": {"counter_delta": {"daemon_markdown_served": 2}}},
            ]
        )
        assert run(row) == ["synthetic step 1: daemon_markdown_served moved by 1, expected 2"]

    def test_origin_saw_and_origin_saw_absent(self):
        psm = ["If-None-Match", MARKDOWN_ETAG]
        row = synthetic(
            [
                {"request": {"method": "GET", "path": "/page", "headers": [psm]},
                 "expect": {"origin_saw_absent": ["If-None-Match"]}},
                {"request": {"method": "GET", "path": "/page", "headers": [["If-None-Match", 'W/"v1"']]},
                 "expect": {"origin_saw": {"If-None-Match": 'W/"v1"'}}},
            ]
        )
        assert run(row) == []
        failures = run(row, FakeProvider({"leak_conditionals"}))
        assert len(failures) == 1 and "the origin saw If-None-Match" in failures[0], failures

    def test_markdown_etag_before_any_markdown_200_fails(self):
        row = synthetic(
            [{"request": {"method": "GET", "path": "/page", "headers": [["If-None-Match", "$markdown_etag"]]},
              "expect": {"status": 200}}]
        )
        failures = run(row)
        assert len(failures) == 1 and "$markdown_etag" in failures[0], failures

    def test_content_type_without_parameters_compares_the_media_type(self):
        row = synthetic([{"request": GET_PAGE, "expect": {"content_type": "text/html"}}])
        assert run(row) == []
        row = synthetic([{"request": GET_PAGE, "expect": {"content_type": "text/html; charset=latin1"}}])
        assert len(run(row)) == 1

    def test_stored_lifetime_and_sidecar_absent(self):
        row = synthetic(
            [{"request": GET_PAGE,
              "expect": {"stored": True, "stored_lifetime_s": 60, "sidecar_absent": ["Cache-Control"]}}]
        )
        assert run(row) == [
            "synthetic step 0: stored lifetime 300 s, expected 60 s",
            "synthetic step 0: the stored header block carries Cache-Control",
        ]


class TestSettle:
    def test_a_store_committed_after_the_answer_is_seen_by_stored_false(self):
        # The fake stores every page; with late_commit the entry exists only
        # once settle() ran, so a stored:false check must settle first.
        row = synthetic([{"request": GET_PAGE, "expect": {"stored": False}}])
        failures = run(row, FakeProvider({"late_commit"}))
        assert failures == ["synthetic step 0: stored"], failures

    def test_a_late_commit_still_passes_a_correct_row(self):
        assert run(ROWS["live-head-markdown"], FakeProvider({"late_commit"})) == []

    def test_settle_comes_before_every_volume_and_counter_read(self):
        provider = FakeProvider()
        row = synthetic([{"request": GET_PAGE, "expect": {"stored": True,
                          "counter_delta": {"daemon_html_stored": 1}}}])
        assert run(row, provider) == []
        calls = provider.calls
        request = calls.index("request GET /page")
        assert "settle" in calls[:request], calls
        assert "settle" in calls[request:], calls


class TestStepCounters:
    def test_counter_delta_covers_the_pre_ops(self):
        # The background request commits while step 1's pre releases it; the
        # delta of step 1 must include that commit.
        row = synthetic(
            [
                {"request": GET_PAGE, "pre": [{"hold_origin": {}}], "background": True,
                 "expect": {"status": 200}},
                {"request": GET_MD, "pre": [WAIT_HELD, {"release_origin": {}}],
                 "expect": {"counter_delta": {"daemon_html_stored": 1}}},
            ]
        )
        assert run(row) == []

    @pytest.mark.parametrize("key,value", [
        ("counter_delta", {"daemon_html_stored": 1}),
        ("stored", True),
        ("stored_lifetime_s", 300),
        ("sidecar_absent", ["X"]),
        ("origin_saw", {"X": "1"}),
        ("origin_saw_absent", ["X"]),
        ("differential", {"against": ["off"]}),
    ])
    def test_a_background_step_may_not_assert_state(self, key, value):
        row = synthetic(
            [
                {"request": GET_PAGE, "background": True, "expect": {"status": 200, key: value}},
                {"request": GET_PAGE, "expect": {"status": 200}},
            ]
        )
        assert conf.validate_row(row, BODIES) == [
            f"synthetic: step 0 is a background step and cannot assert {key}"]


class LaggingProvider(FakeProvider):
    """Process "b" keeps serving the Markdown copy for `lag_s` after a
    purge (by the runner's clock), as a process that has not polled yet
    would; with `flap`, it serves it again once after its first miss."""

    def __init__(self, clock, lag_s: float, flap: bool = False, **kw) -> None:
        super().__init__(**kw)
        self.clock = clock
        self.lag_s = lag_s
        self.flap = flap
        self.purged_at: Optional[float] = None
        self.stale_copy: Dict[str, str] = {}
        self.missed = False
        self.processes: List[Optional[str]] = []

    def _stale_purge(self) -> None:
        self.stale_copy = dict(self.markdown)
        self.purged_at = self.clock()

    def purge_url(self, url, form) -> None:
        self._stale_purge()
        super().purge_url(url, form)

    def purge_global(self, via) -> None:
        self._stale_purge()
        super().purge_global(via)

    def request(self, method, path, host, headers, process=None) -> Response:
        self.processes.append(process)
        accept = ", ".join(v for n, v in headers if n.lower() == "accept")
        if process == "b" and self.purged_at is not None and "text/markdown" in accept \
                and path in self.stale_copy:
            lagging = self.clock() - self.purged_at < self.lag_s
            if lagging or (self.flap and self.missed):
                self.flap = self.flap and not self.missed
                self.markdown[path] = self.stale_copy[path]
                try:
                    return self._markdown(method, path, [])
                finally:
                    del self.markdown[path]
            self.missed = True
        return super().request(method, path, host, headers, process)


HEAD_MD = {"method": "HEAD", "path": "/page", "headers": [["Accept", "text/markdown"]]}


def window_row(purge=None, **window) -> dict:
    w = {"stale_max_s": 3, "margin_s": 2, "observe_s": 10, "every_s": 0.25,
         "stale": {"content_type": "text/markdown; charset=utf-8"}}
    w.update(window)
    return synthetic([
        {"request": GET_PAGE, "expect": {"stored": True}},
        {"request": HEAD_MD, "process": "b", "pre": [{"wait_markdown": {"timeout_s": 5}}],
         "expect": {"status": 200, "content_type": "text/markdown; charset=utf-8"}},
        {"request": HEAD_MD, "process": "b",
         "pre": [purge or {"purge_url": {"url": "/page", "form": "PURGE"}}],
         "window": w, "expect": {"status": 200, "content_type": "text/html"}},
    ])


class TestWindow:
    def test_a_process_that_catches_up_within_the_interval_passes(self):
        clock = FakeClock()
        provider = LaggingProvider(clock, lag_s=2.9)
        runner = conf.RowRunner(provider, window_row(), BODIES, sleep=clock.sleep, clock=clock)
        assert runner.run() == []
        record = runner.windows[0]
        assert record["stale"] > 0 and record["miss"] > 0
        assert record["last_stale_s"] < 3 <= record["first_miss_s"] + 0.25
        # It kept watching until observe_s, every request on process b.
        assert clock.now >= 10
        assert set(provider.processes[2:]) == {"b"}

    def test_the_margin_is_allowed(self):
        clock = FakeClock()
        assert run(window_row(), LaggingProvider(clock, lag_s=4.9), clock) == []

    def test_a_process_serving_past_the_interval_and_margin_fails(self):
        clock = FakeClock()
        failures = run(window_row(), LaggingProvider(clock, lag_s=5.6), clock)
        assert failures == ["synthetic step 2: the pre-purge entry was still served for a "
                            "request sent 5.25 s after the purge (allowed: 3 s poll interval "
                            "+ 2 s margin)"], failures

    def test_a_process_that_never_catches_up_fails(self):
        clock = FakeClock()
        failures = run(window_row(), LaggingProvider(clock, lag_s=1e9), clock)
        assert len(failures) == 1 and "still served" in failures[0], failures

    def test_a_stale_answer_after_a_miss_fails(self):
        clock = FakeClock()
        failures = run(window_row(), LaggingProvider(clock, lag_s=1.0, flap=True), clock)
        assert len(failures) == 1, failures
        assert "after a miss at 1.00 s" in failures[0], failures

    def test_a_global_purge_starts_the_window_too(self):
        clock = FakeClock()
        row = window_row(purge={"purge_global": {"via": "admin"}})
        assert run(row, LaggingProvider(clock, lag_s=2.0), clock) == []

    def test_a_miss_is_checked_against_expect(self):
        clock = FakeClock()
        row = window_row()
        row["live"]["steps"][2]["expect"]["status"] = 404
        failures = run(row, LaggingProvider(clock, lag_s=1.0), clock)
        assert failures == ["synthetic step 2: status 200, expected 404"], failures

    @pytest.mark.parametrize("change,error", [
        (lambda s: s.pop("process"), "a window step names the process it watches"),
        (lambda s: s.update(pre=[]), "a window step starts at a purge in its pre ops"),
        (lambda s: s.update(background=True), "a window step cannot be a background step"),
        (lambda s: s["expect"].update(stored=True), "a window step cannot assert stored"),
        (lambda s: s["window"].update(observe_s=5), "window observe_s must outlast"),
        (lambda s: s["window"].update(margin_s=0), "window margin_s must be a positive number"),
        (lambda s: s["window"].update(extra=1), "unknown step 2 window key extra"),
        (lambda s: s["window"]["stale"].update(content_type="text/html"),
         "window stale and expect name the same content type"),
    ])
    def test_validation(self, change, error):
        row = window_row()
        change(row["live"]["steps"][2])
        errors = conf.validate_row(row, BODIES)
        assert any(error in e for e in errors), errors

    def test_the_files_window_rows_bound_the_poll_interval_they_configure(self):
        rows = [r for r in ROWS.values()
                if any("window" in s for s in r["live"]["steps"])]
        assert {r["id"] for r in rows} >= {"live-race-cross-process-window-url",
                                          "live-race-cross-process-window-global"}
        for row in rows:
            poll = row["live"]["vhost"]["poll_interval_s"]
            for step in row["live"]["steps"]:
                if "window" in step:
                    assert step["window"]["stale_max_s"] == poll, row["id"]
                    assert step["process"] == "b", row["id"]


class TestHeldOrigin:
    def _row(self):
        return synthetic([
            {"request": GET_PAGE, "pre": [{"hold_origin": {}}], "background": True,
             "expect": {"status": 200}},
            {"request": GET_MD, "pre": [WAIT_HELD, {"purge_url": {"url": "/page"}},
                                        {"release_origin": {}}],
             "expect": {"status": 200}},
        ])

    def test_the_purge_waits_for_the_held_request(self):
        provider = FakeProvider()
        assert run(self._row(), provider) == []
        # The held GET reached the origin before the purge went out.
        assert provider.calls.index("request GET /page") < provider.calls.index(
            "purge_url /page PURGE")

    def test_an_origin_that_never_holds_fails_at_the_deadline(self):
        clock = FakeClock()
        failures = run(self._row(), FakeProvider({"never_holds"}), clock)
        assert "synthetic step 1: the origin never held GET /page within 5 s" in failures, failures
        assert clock.now >= 5

    @pytest.mark.parametrize("pre", [
        [{"purge_url": {"url": "/page"}}, {"release_origin": {}}],
        [{"purge_url": {"url": "/page"}}, WAIT_HELD, {"release_origin": {}}],
        [{"release_origin": {}}, WAIT_HELD],
    ])
    def test_a_release_without_a_wait_first_is_invalid(self, pre):
        row = self._row()
        row["live"]["steps"][1]["pre"] = pre
        errors = conf.validate_row(row, BODIES)
        assert any("without waiting for the held request first" in e for e in errors), errors


class TestProcesses:
    def _row(self):
        return window_row()

    def test_distinct_processes_pass(self):
        clock = FakeClock()
        assert run(self._row(), LaggingProvider(clock, lag_s=1.0), clock) == []

    def test_one_process_behind_two_names_fails(self):
        clock = FakeClock()
        row = self._row()
        row["live"]["steps"][0]["process"] = "a"
        failures = run(row, LaggingProvider(clock, lag_s=1.0, defects={"same_process"}), clock)
        assert failures == ["synthetic: processes a and b are the same server process (101)"], failures

    def test_a_purge_answered_by_the_watched_process_fails(self):
        clock = FakeClock()
        failures = run(self._row(), LaggingProvider(clock, lag_s=1.0, defects={"purge_on_b"}), clock)
        assert failures == ["synthetic: the purge was answered by the watched process b (['102'])"], failures

    def test_a_name_answered_by_two_processes_fails(self):
        class Drifting(LaggingProvider):
            def process_ids(self):
                out = super().process_ids()
                out["b"] = {"102", "103"}
                return out

        clock = FakeClock()
        failures = run(self._row(), Drifting(clock, lag_s=1.0), clock)
        assert failures == ["synthetic: process b was answered by 2 server processes "
                            "['102', '103'], expected exactly one"], failures

    def test_a_transport_error_in_a_window_is_a_clear_failure(self):
        class Resetting(LaggingProvider):
            def request(self, method, path, host, headers, process=None):
                if self.purged_at is not None and process == "b":
                    raise ConnectionResetError("reset")
                return super().request(method, path, host, headers, process)

        clock = FakeClock()
        failures = run(self._row(), Resetting(clock, lag_s=1.0), clock)
        assert failures == ["synthetic step 2: the request sent 0.00 s after the purge failed "
                            "in transport: ConnectionResetError('reset')"], failures


class TestLaneSkips:
    ROWS_BY_ID = {
        "all": {"id": "all"},
        "apache-only": {"id": "apache-only", "ports": ["apache"]},
        "nginx-only": {"id": "nginx-only", "ports": ["nginx"]},
    }

    def test_the_apache_lane_collects_only_its_rows(self):
        kept, left = conf.lane_rows(list(self.ROWS_BY_ID.values()), "apache")
        assert [r["id"] for r in kept] == ["all", "apache-only"]
        assert [r["id"] for r in left] == ["nginx-only"]

    def test_other_lanes_collect_the_whole_table(self):
        for port in ("nginx", "iis", None):
            kept, left = conf.lane_rows(list(self.ROWS_BY_ID.values()), port)
            assert len(kept) == 3 and left == []

    def test_any_skip_on_the_apache_lane_is_a_violation(self):
        out = conf.skip_violations("apache", {"all": "x"}, self.ROWS_BY_ID)
        assert out == ["all: skipped on the apache lane, which allows no skip (x)"]

    def test_nginx_may_skip_only_rows_for_other_ports(self):
        assert conf.skip_violations("nginx", {"apache-only": "r"}, self.ROWS_BY_ID) == []
        assert conf.skip_violations("nginx", {"all": "r", "nginx-only": "r"}, self.ROWS_BY_ID) == [
            "all: skipped on the nginx lane, but its ports include nginx (r)",
            "nginx-only: skipped on the nginx lane, but its ports include nginx (r)",
        ]

    def test_lane_port(self):
        assert conf.lane_port("auto") == "apache"
        assert conf.lane_port("apache") == "apache"
        assert conf.lane_port("nginx") == "nginx"
        assert conf.lane_port("iis") == "iis"
        assert conf.lane_port("envoy") is None

    def test_every_apache_lane_row_runs_on_the_apache_provider_port(self):
        kept, _ = conf.lane_rows(list(ROWS.values()), "apache")
        assert all(conf.skip_reason(r, "apache") is None for r in kept)


class TestDifferential:
    def test_allow_vary_accept_requires_the_token(self):
        failures = run(ROWS["live-differential-agent-optimize-on"], FakeProvider({"no_vary_accept"}))
        assert any("carries no Vary: Accept" in f for f in failures), failures


class TestRawLines:
    def test_the_provider_must_return_header_lines_not_a_mapping(self):
        class MappingProvider(FakeProvider):
            def request(self, *a, **k):
                r = super().request(*a, **k)
                return Response(r.status, dict(r.headers), r.body)

        failures = run(synthetic([{"request": GET_PAGE, "expect": {"status": 200}}]), MappingProvider())
        assert failures == ["synthetic step 0: the provider returned header lines that are "
                            "not a list of (name, value) pairs"], failures

    def test_the_path_reaches_the_provider_byte_for_byte(self):
        provider = FakeProvider()
        path = "//page/%2F/./../%u0041::$DATA"
        row = synthetic([{"request": {"method": "GET", "path": path, "headers": []},
                          "expect": {"status": 200}}])
        assert run(row, provider) == []
        assert provider.paths == [path]

    def test_send_raw_keeps_every_line_and_the_path(self):
        import socket
        seen = {}
        srv = socket.socket()
        srv.bind(("127.0.0.1", 0))
        srv.listen(1)

        def serve():
            conn, _ = srv.accept()
            data = b""
            while b"\r\n\r\n" not in data:
                data += conn.recv(4096)
            seen["line"] = data.split(b"\r\n", 1)[0]
            seen["headers"] = data.split(b"\r\n")[1:]
            conn.sendall(b"HTTP/1.1 200 OK\r\nVary: Accept\r\nVary: Accept\r\n"
                         b"Content-Length: 2\r\nConnection: close\r\n\r\nok")
            conn.close()

        t = threading.Thread(target=serve, daemon=True)
        t.start()
        r = conf.send_raw("127.0.0.1", srv.getsockname()[1], "GET", "//a/%2F/../b",
                          "www.example.test", [("Accept", "text/markdown"), ("Accept", "text/html")])
        t.join()
        srv.close()
        assert seen["line"] == b"GET //a/%2F/../b HTTP/1.1"
        assert b"Accept: text/markdown" in seen["headers"]
        assert b"Accept: text/html" in seen["headers"]
        assert b"Host: www.example.test" in seen["headers"]
        assert r.status == 200 and r.body == b"ok"
        assert r.lines("Vary") == ["Accept", "Accept"]


class TestHeadersOnly:
    def _row(self, extra):
        return synthetic([{"request": GET_PAGE, "expect": {
            "headers_exact": {"Content-Type": {"count": 1}, "Cache-Control": {"count": 1},
                              "Vary": {"count": 1}, "Content-Length": {"count": 1}},
            "headers_only": True}}])

    def test_transfer_encoding_beside_content_length_fails(self):
        failures = run(self._row(None), FakeProvider({"chunked_and_length"}))
        assert any("Transfer-Encoding beside Content-Length" in f for f in failures), failures

    def test_a_repeated_transport_line_fails(self):
        class TwoDates(FakeProvider):
            def request(self, *a, **k):
                r = super().request(*a, **k)
                return Response(r.status, r.headers + [("Date", "a"), ("Date", "b")], r.body)

        row = synthetic([{"request": GET_PAGE, "expect": {
            "headers_exact": {"Content-Type": {"count": 1}, "Cache-Control": {"count": 1},
                              "Vary": {"count": 1}},
            "headers_only": True}}])
        failures = run(row, TwoDates())
        assert failures == ["synthetic step 0: 2 Date lines; a transport line may appear once"], failures


class TestAgainIfBusy:
    """A second request only for an entry that another process held."""

    class Misses(FakeProvider):
        def __init__(self, *moves):
            super().__init__()
            self.moves = list(moves)
            self.sent = 0

        def request(self, *a, **k):
            r = super().request(*a, **k)
            self.sent += 1
            if not self.moves:
                return Response(304, [], b"")
            for name, by in self.moves.pop(0).items():
                name = f"daemon_markdown_fallthrough_{name}"
                self.stats[name] = self.stats.get(name, 0) + by
            return Response(200, r.headers, r.body)

    def _run(self, *moves, **step):
        provider = self.Misses(*moves)
        failures = run(synthetic([{"request": GET_PAGE, "expect": {"status": 304},
                                   **{"again_if_busy": True, **step}}]), provider)
        return failures, provider.sent

    def test_a_held_entry_is_asked_for_once_more(self):
        assert self._run({"busy": 1}) == ([], 2)

    def test_an_answer_as_expected_is_not_asked_for_again(self):
        assert self._run() == ([], 1)

    @pytest.mark.parametrize("moved", [
        {"absent": 1}, {"binding_stale": 1}, {}, {"busy": 1, "absent": 1}, {"busy": 2}])
    def test_any_other_miss_fails_at_once(self, moved):
        failures, sent = self._run(moved)
        assert failures == ["synthetic step 0: status 200, expected 304"]
        assert sent == 1

    def test_a_second_held_entry_fails(self):
        failures, sent = self._run({"busy": 1}, {"busy": 1})
        assert failures == ["synthetic step 0: status 200, expected 304"]
        assert sent == 2

    def test_a_step_without_the_key_fails_at_once(self):
        provider = self.Misses({"busy": 1})
        assert run(synthetic([{"request": GET_PAGE, "expect": {"status": 304}}]), provider)
        assert provider.sent == 1

    def test_the_key_is_refused_beside_an_expectation_that_counts(self):
        for expect in ({"origin_requests_delta": 0}, {"counter_delta": {"x": 1}}):
            row = synthetic([{"request": GET_PAGE, "again_if_busy": True,
                              "expect": {"status": 304, **expect}}])
            assert any("again_if_busy" in e for e in conf.validate_row(row, BODIES)), expect


class TestAppliedKnobs:
    def test_a_knob_the_provider_did_not_apply_fails_the_row(self):
        failures = run(ROWS["live-markdown-first-request-html-then-markdown"],
                       FakeProvider({"ignores_header_add"}))
        assert failures == ["live-markdown-first-request-html-then-markdown: the provider did "
                            "not apply header_add"], failures

    def test_setup_must_report_what_it_applied(self):
        class Silent(FakeProvider):
            def setup(self, *a):
                super().setup(*a)
                return None

        failures = run(synthetic([{"request": GET_PAGE, "expect": {"status": 200}}]), Silent())
        assert failures == ["synthetic: the provider did not apply agent_optimize, mode, "
                            "origin.body_ref, origin.headers, origin.status"], failures


class TestWorkerState:
    FULL = {"html_mode": "full", "agent_optimize": True}

    def test_the_full_worker_row_names_the_full_worker(self):
        row = ROWS["live-markdown-from-full-worker"]
        assert row["live"]["worker"] == self.FULL
        assert set(row["ports"]) == conf.CACHED_HTML_PORTS
        assert conf.validate_row(row, BODIES) == []

    def test_a_worker_in_that_state_that_says_so_matches(self):
        stated = {"html_mode": "full", "agent_optimize": True, "module_markdown": 1}
        assert conf.worker_state_mismatches(self.FULL, stated) == []

    def test_another_mode_does_not_match(self):
        stated = {"html_mode": "markdown-static", "agent_optimize": True, "module_markdown": 1}
        assert conf.worker_state_mismatches(self.FULL, stated) == [
            "worker html_mode is 'markdown-static', the row needs 'full'"]

    def test_a_worker_that_does_not_state_module_markdown_does_not_match(self):
        # An older worker or library (-1), or a worker that says no (0): the
        # module would not serve the copy on its statement.
        for module_markdown in (-1, 0):
            stated = {"html_mode": "full", "agent_optimize": True,
                      "module_markdown": module_markdown}
            wrong = conf.worker_state_mismatches(self.FULL, stated)
            assert len(wrong) == 1 and "module_markdown" in wrong[0], wrong

    def test_without_agent_optimization_no_statement_is_needed(self):
        want = {"html_mode": "full", "agent_optimize": False}
        stated = {"html_mode": "full", "agent_optimize": False, "module_markdown": 0}
        assert conf.worker_state_mismatches(want, stated) == []

    def test_the_probe_reads_the_state_through_the_module_calls(self):
        from pagespeed_test_framework import daemon_html_volume_probe as probe

        def lib(mode, entitled, module_markdown=None):
            fake = type("Lib", (), {})()
            fake.ps_read_shared_config_html_mode = lambda path: mode
            fake.ps_read_shared_config_agent_entitled = lambda path: entitled
            if module_markdown is not None:
                fake.ps_read_shared_config_module_markdown = lambda path: module_markdown
            return fake

        assert probe.worker_state(lib(3, 1, 1), "/v") == {
            "html_mode": "full", "agent_optimize": True, "module_markdown": 1}
        assert probe.worker_state(lib(1, 0, 0), "/v") == {
            "html_mode": "markdown-static", "agent_optimize": False, "module_markdown": 0}
        # A library before C API 1.17, and a bad argument.
        assert probe.worker_state(lib(-1, -1), "/v") == {
            "html_mode": None, "agent_optimize": None, "module_markdown": -1}

    @pytest.mark.parametrize("worker,error", [
        ({"html_mode": "fast"}, "worker html_mode fast"),
        ({"agent_optimize": "yes"}, "worker agent_optimize is not a boolean"),
        ({}, "worker names no state"),
        ({"gzip_level": 1}, "unknown worker key gzip_level"),
    ])
    def test_a_malformed_worker_is_refused(self, worker, error):
        row = synthetic([{"request": GET_PAGE, "expect": {"status": 200}}], worker=worker)
        assert f"synthetic: {error}" in conf.validate_row(row, BODIES)


class TestProviderPorts:
    def test_every_provider_module_has_its_port_listed_and_back(self):
        import os
        here = os.path.dirname(os.path.abspath(conf.__file__))
        modules = {f[len("daemon_html_provider_"):-3] for f in os.listdir(here)
                   if f.startswith("daemon_html_provider_") and f.endswith(".py")}
        assert modules == set(conf.PROVIDER_PORTS)
        assert set(conf.PROVIDER_PORTS) <= set(conf.PORTS)

    def test_a_port_without_a_provider_is_skipped(self, monkeypatch):
        monkeypatch.setattr(conf, "PROVIDER_PORTS", frozenset())
        assert conf.load_provider("iis", object()) is None

    def test_a_listed_port_whose_provider_is_missing_fails(self, monkeypatch):
        monkeypatch.setattr(conf, "PROVIDER_PORTS", frozenset(["no-such-port"]))
        with pytest.raises(ModuleNotFoundError):
            conf.load_provider("no-such-port", object())


class CodedProvider(FakeProvider):
    """Serves the Markdown copy gzip-coded to a request that accepts gzip,
    and knows whether its coded copies are stored."""

    def __init__(self, defects=(), coded_after: int = 0) -> None:
        super().__init__(defects)
        self.coded_after = coded_after
        self.coded_polls = 0
        self.restarts: List[tuple] = []

    def request(self, method, path, host, headers, process=None) -> Response:
        r = super().request(method, path, host, headers, process)
        ae = ", ".join(v for n, v in headers if n.lower() == "accept-encoding")
        if r.status == 200 and "gzip" in ae and any(
                v.startswith("text/markdown") for v in r.lines("Content-Type")):
            body = r.body if "wrong_bytes" not in self.defects else r.body + b"x"
            coded = gzip.compress(body)
            lines = [(n, v) for n, v in r.headers if n.lower() != "content-length"]
            lines += [("Content-Encoding", "gzip"), ("Content-Length", str(len(coded)))]
            r = Response(200, lines, b"" if method == "HEAD" else coded)
        return r

    def coded_ready(self, path, host, codings) -> bool:
        self.coded_polls += 1
        return self.coded_polls > self.coded_after

    def restart_worker(self, gzip_level, brotli_level) -> None:
        if "no_restart" in self.defects:
            raise ProviderUnsupported("cannot restart the worker")
        self.restarts.append((gzip_level, brotli_level))


GET_MD_GZIP = {"method": "GET", "path": "/page",
               "headers": [["Accept", "text/markdown"], ["Accept-Encoding", "gzip"]]}
CODED_STEPS = [
    {"request": GET_PAGE, "expect": {"stored": True}},
    {"request": GET_MD, "pre": [{"wait_markdown": {"timeout_s": 5}},
                               {"wait_coded": {"codings": ["br", "gzip"], "timeout_s": 5}}],
     "expect": {"status": 200}},
    {"request": GET_MD_GZIP,
     "expect": {"status": 200, "decoded_equals_step": 1,
                "header_equals_step": {"ETag": 1}}},
]


class TestCodedCopies:
    def test_a_coded_body_that_decodes_to_the_plain_copy_passes(self):
        provider = CodedProvider(coded_after=2)
        assert run(synthetic(CODED_STEPS), provider) == []
        assert provider.coded_polls == 3

    def test_a_coded_body_of_other_bytes_fails(self):
        failures = run(synthetic(CODED_STEPS), CodedProvider({"wrong_bytes"}))
        assert any("the decoded body" in f for f in failures), failures

    def test_a_header_that_differs_from_the_earlier_step_fails(self):
        steps = copy.deepcopy(CODED_STEPS)
        steps[2]["expect"]["header_equals_step"] = {"Content-Length": 1}
        failures = run(synthetic(steps), CodedProvider())
        assert any("Content-Length" in f and "step 1 had" in f for f in failures), failures

    def test_coded_copies_never_stored_fail_at_the_deadline(self):
        failures = run(synthetic(CODED_STEPS), CodedProvider(coded_after=10**6))
        assert any("br/gzip copies not stored within 5 s" in f for f in failures), failures

    def test_a_provider_without_a_coded_probe_fails_the_row(self):
        failures = run(synthetic(CODED_STEPS), FakeProvider())
        assert any("no coded-copy probe" in f for f in failures), failures

    def test_restart_worker_reaches_the_provider_or_fails(self):
        steps = copy.deepcopy(CODED_STEPS)
        steps[0]["pre"] = [{"restart_worker": {"gzip_level": 0, "brotli_level": 0}}]
        provider = CodedProvider()
        assert run(synthetic(steps), provider) == []
        assert provider.restarts == [(0, 0)]
        failures = run(synthetic(steps), CodedProvider({"no_restart"}))
        assert any("cannot restart the worker" in f for f in failures), failures

    def test_a_vary_list_compares_by_token(self):
        steps = copy.deepcopy(CODED_STEPS)
        steps[2]["expect"]["headers_exact"] = {
            "Vary": {"count": 1, "tokens": ["Accept", "Accept-Encoding"]}}
        assert run(synthetic(steps), CodedProvider()) == []
        steps[2]["expect"]["headers_exact"]["Vary"]["tokens"] = ["Accept-Encoding", "Accept"]
        failures = run(synthetic(steps), CodedProvider())
        assert any("expected the list Accept-Encoding, Accept" in x for x in failures), failures

    def test_decode_body(self):
        plain = Response(200, [("Content-Type", "text/markdown")], b"abc")
        assert conf.decode_body(plain) == b"abc"
        gz = Response(200, [("Content-Encoding", "gzip")], gzip.compress(b"abc"))
        assert conf.decode_body(gz) == b"abc"
        with pytest.raises(ValueError):
            conf.decode_body(Response(200, [("Content-Encoding", "gzip"),
                                            ("Content-Encoding", "br")], b""))
        with pytest.raises(ValueError):
            conf.decode_body(Response(200, [("Content-Encoding", "zstd")], b""))

    def test_decode_body_br_prefers_the_brotli_module(self, monkeypatch):
        class FakeBrotli:
            @staticmethod
            def decompress(data):
                if data != b"coded":
                    raise RuntimeError("bad stream")
                return b"abc"
        monkeypatch.setattr(conf, "_brotli_module", lambda: FakeBrotli)
        monkeypatch.setattr(conf, "_brotli_decoder", lambda: None)
        br = Response(200, [("Content-Encoding", "br")], b"coded")
        assert conf.decode_body(br) == b"abc"
        with pytest.raises(ValueError, match="does not decode"):
            conf.decode_body(Response(200, [("Content-Encoding", "br")], b"junk"))

    def test_decode_body_br_through_libbrotlidec(self, monkeypatch):
        class FakeLib:
            @staticmethod
            def BrotliDecoderDecompress(size, data, out_size, out):
                if data != b"coded":
                    return 0
                ctypes.memmove(out, b"abc", 3)
                out_size._obj.value = 3
                return 1
        monkeypatch.setattr(conf, "_brotli_module", lambda: None)
        monkeypatch.setattr(conf, "_brotli_decoder", lambda: FakeLib)
        assert conf.decode_body(Response(200, [("Content-Encoding", "br")], b"coded")) == b"abc"
        with pytest.raises(ValueError, match="does not decode"):
            conf.decode_body(Response(200, [("Content-Encoding", "br")], b"junk"))

    def test_decode_body_br_without_a_decoder(self, monkeypatch):
        monkeypatch.setattr(conf, "_brotli_module", lambda: None)
        monkeypatch.setattr(conf, "_brotli_decoder", lambda: None)
        with pytest.raises(ValueError, match="no brotli decoder"):
            conf.decode_body(Response(200, [("Content-Encoding", "br")], b"x"))

    @pytest.mark.parametrize("change,error", [
        (lambda s: s[2]["expect"].update(decoded_equals_step=2), "names no earlier step"),
        (lambda s: s[2]["expect"].update(decoded_equals_step=9), "names no earlier step"),
        (lambda s: s[2]["expect"].update(header_equals_step={"ETag": True}),
         "names no earlier step"),
        (lambda s: s[1]["pre"][1]["wait_coded"].update(codings=["zstd"]), "wait_coded names"),
        (lambda s: s[1]["pre"][1]["wait_coded"].update(codings=[]), "wait_coded names"),
        (lambda s: s[0].update(pre=[{"restart_worker": {"gzip_level": 0}}]),
         "restart_worker names gzip_level and brotli_level"),
    ])
    def test_validation(self, change, error):
        steps = copy.deepcopy(CODED_STEPS)
        change(steps)
        errors = conf.validate_row(synthetic(steps), BODIES)
        assert any(error in e for e in errors), errors


class TestHeaderHelpers:
    def test_vary_without_accept_takes_one_token(self):
        lines = [("Vary", "Accept-Encoding, Accept"), ("X", "1"), ("Vary", "Accept")]
        assert conf._vary_without_accept(lines) == (
            [("Vary", "Accept-Encoding"), ("X", "1"), ("Vary", "Accept")], True)
        assert conf._vary_without_accept([("Vary", "Accept")]) == ([], True)
        assert conf._vary_without_accept([("Vary", "Cookie")]) == ([("Vary", "Cookie")], False)



class TestShards:
    """PAGESPEED_DHC_SHARD: the assignment every shard computes alike."""

    @staticmethod
    def _items(port):
        kept, _, audit = conf.table_items(CASES, port)
        return kept, audit

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    def test_ids_are_unique_within_each_kind(self, port):
        kept, audit = self._items(port)
        assert len({r["id"] for r in kept}) == len(kept)
        assert len({r["id"] for r in audit}) == len(audit)

    def test_item_keys(self):
        assert conf.item_key("system/test_daemon_html_conformance.py::test_live_row[live-x-1]") == \
            ("live", "live-x-1")
        assert conf.item_key(
            "system/test_daemon_html_conformance.py::test_live_row_mode_audit[live-x-in-m]") == \
            ("audit", "live-x-in-m")
        assert conf.item_key("system/test_daemon_html_conformance.py::test_other") is None
        assert conf.item_key("system/test_other.py::test_live_row[a]") is None

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    @pytest.mark.parametrize("n", [1, 2, 3, 4, 7, conf.SHARD_MAX])
    def test_the_assignment_is_total_disjoint_and_deterministic(self, port, n):
        kept, audit = self._items(port)
        a = conf.shard_rows(kept, audit, n, port)
        want = {("live", r["id"]) for r in kept} | {("audit", r["id"]) for r in audit}
        assert set(a) == want  # every item, each in exactly one shard (a dict)
        assert set(a.values()) == set(range(1, n + 1))  # no shard is empty
        assert conf.shard_rows(list(reversed(kept)), list(reversed(audit)), n, port) == a
        assert conf.assignment_digest(conf.shard_rows(kept, audit, n, port)) == \
            conf.assignment_digest(a)

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    def test_one_shard_holds_everything(self, port):
        kept, audit = self._items(port)
        assert set(conf.shard_rows(kept, audit, 1, port).values()) == {1}

    @pytest.mark.parametrize("port", sorted(conf.CACHED_HTML_PORTS))
    @pytest.mark.parametrize("n", [2, 3, 4, 8])
    def test_the_heaviest_shard_is_at_most_one_row_above_the_ideal(self, port, n):
        kept, audit = self._items(port)
        weights = {("live", r["id"]): conf.row_weight(r, port) for r in kept}
        weights.update({("audit", r["id"]): conf.row_weight(r, port) for r in audit})
        loads = [0.0] * n
        for key, k in conf.shard_rows(kept, audit, n, port).items():
            loads[k - 1] += weights[key]
        assert max(loads) <= sum(loads) / n + max(weights.values()) + 1e-9

    def test_a_skipped_row_weighs_nothing_and_sleeps_count(self):
        row = {"id": "r", "ports": ["apache"],
               "live": {"steps": [{"pre": [{"sleep_s": {"s": 2.5}}, {"purge_global": {}}]},
                                  {"pre": [{"sleep_s": {"s": 1}}]}]}}
        assert conf.row_weight(row, "nginx") == 0.0
        assert conf.row_weight(row, "apache") == pytest.approx(3.5 + conf.ROW_OVERHEAD_S["apache"])

    def test_the_digest_names_the_assignment(self):
        a = {("live", "a"): 1, ("audit", "a"): 2}
        assert conf.assignment_digest(a) == hashlib.sha256(
            b"audit\ta\t2\nlive\ta\t1\n").hexdigest()
        assert conf.assignment_digest({("live", "a"): 2, ("audit", "a"): 1}) != conf.assignment_digest(a)

    def test_a_duplicate_id_or_a_shard_count_out_of_range_is_refused(self):
        kept, audit = self._items("nginx")
        with pytest.raises(ValueError):
            conf.shard_rows(kept + kept[:1], audit, 2, "nginx")
        for n in (0, conf.SHARD_MAX + 1):
            with pytest.raises(ValueError):
                conf.shard_rows(kept, audit, n, "nginx")

    def test_parse_shard(self):
        assert conf.parse_shard({}) is None
        assert conf.parse_shard({"PAGESPEED_DHC_PARTIAL": "1"}) is None
        assert conf.parse_shard({"PAGESPEED_DHC_SHARD": "2/3"}) == (2, 3)
        assert conf.parse_shard({"PAGESPEED_DHC_SHARD": "16/16"}) == (16, 16)
        for bad in ("", "3", "0/3", "4/3", "1/17", "1/0", "-1/3", "1/3 ", "x/3", "02/3"):
            with pytest.raises(ValueError):
                conf.parse_shard({"PAGESPEED_DHC_SHARD": bad})
        with pytest.raises(ValueError, match="PAGESPEED_DHC_PARTIAL"):
            conf.parse_shard({"PAGESPEED_DHC_SHARD": "1/2", "PAGESPEED_DHC_PARTIAL": "1"})


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))


# ---------------------------------------------------------------------------
# A row that purged ends in a later second than its purge: a page stored in the
# second of a purge counts as purged, the next row's first page too.


@pytest.mark.parametrize("pre, passes_s, waits", [
    ([{"purge_url": {"url": "/page"}}], 0.0, [0.85]),
    ([{"purge_global": {"via": "admin"}}], 0.0, [0.85]),
    ([{"purge_global": {"via": "admin"}}], 0.7, [0.15]),
    ([{"purge_global": {"via": "admin"}}], 0.8, []),
    ([], 0.0, []),
])
def test_a_row_that_purged_ends_in_a_later_second(pre, passes_s, waits):
    clock = FakeClock()
    clock.now = 100.25

    class Provider(FakeProvider):
        def teardown(self):
            super().teardown()
            clock.now += passes_s

    row = synthetic([{"request": GET_PAGE, "pre": pre, "expect": {"status": 200}}])
    assert conf.run_row(Provider(), row, BODIES, sleep=clock.sleep, clock=clock,
                        wall=clock) == []
    assert clock.slept == pytest.approx(waits)
    assert int(clock.now) > 100 or not pre
