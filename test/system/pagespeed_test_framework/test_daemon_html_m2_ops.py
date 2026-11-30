#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the live ops of serving cached HTML (daemon_html_m2_ops)
and the adversarial origin harness (daemon_html_adversarial).

No web server runs. CachingFakeProvider stands in for a server port that
serves stored HTML: misses go to the real adversarial origin app (in this
process, over loopback), a fake rewriter stamps a fresh nonce into every
response it sends, hits replay the stored page with Age, and the
credentialed policy decides what is stored and read. Its `defects` make it
misbehave in one named way, which is how these tests prove the ops notice.

Run with: python -m pytest -v test_daemon_html_m2_ops.py
"""

import copy
import os
import secrets
import subprocess
import sys
import threading
import time
from typing import Dict, List, Optional

import pytest

from pagespeed_test_framework import daemon_html_adversarial as adv
from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework import daemon_html_m2_ops as m2
from pagespeed_test_framework.daemon_html_conformance import (
    HeaderLines,
    Provider,
    ProviderUnsupported,
    Response,
    StoredEntry,
)

CASES = conf.load_cases()
BODIES = CASES["bodies"]
ALL_ROWS = {r["id"]: r for r in CASES["rows"]}
APP = adv.app()
GPTBOT = "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)"


def page(token: str, cred: str, extra: str = "") -> bytes:
    """A body shaped like the origin's: its token and credential-hash
    fields, and room for whatever differs."""
    return ("<!DOCTYPE html>\n<html><head><title>t</title></head><body>\n"
            f"<p id=\"origin-token\">origin-token:{token}:origin-token</p>\n"
            f"<p id=\"cred\">cred:{cred}:cred</p>\n{extra}"
            "<p>Some stable text of the page.</p>\n</body></html>\n").encode()


def tok() -> str:
    return secrets.token_hex(16).upper()


def nonce_script(n: str) -> str:
    return f'<script nonce="{n}">document.title += "";</script>\n'


ANON = APP.ANONYMOUS_CRED_HASH
OTHER = APP.credential_hash("session=a1a1a1a1a1a1a1a1", None, None)


# ---------------------------------------------------------------------------
# The bounded mask (the four acceptance rows first)


class TestBoundedMask:
    def test_a_rewriter_nonce_is_masked(self):
        misses = [page(tok(), ANON, nonce_script(secrets.token_hex(12))) for _ in range(3)]
        mask = m2.learn_mask(misses)
        # The origin token and the nonce, one span each.
        assert len(mask) == 2, mask
        hit = page(tok(), ANON, nonce_script(secrets.token_hex(12)))
        assert m2.body_failures(misses[0], hit, mask) == []

    def test_a_cookie_greeting_leak_is_detected(self):
        greet = '<p id="greeting">Hello, {}.</p>\n'
        misses = [page(tok(), ANON, greet.format("guest")) for _ in range(3)]
        mask = m2.learn_mask(misses)
        # The hit was minted for a cookie-bearing request and served to an
        # anonymous one: its greeting and its credential hash are another's.
        hit = page(tok(), OTHER, greet.format("session=a1a1a1a1a1a1a1a1"))
        failures = m2.body_failures(misses[0], hit, mask)
        assert any("credential-hash field" in f for f in failures), failures
        assert any("outside the learned mask" in f and "session" in f for f in failures), failures

    def test_more_than_eight_spans_fails_rather_than_widening(self):
        def body() -> bytes:
            return page(tok(), ANON, "".join(
                f"<p>v{i}={secrets.token_hex(4)}</p><p>stable {i}</p>\n" for i in range(8)))
        misses = [body() for _ in range(3)]
        with pytest.raises(m2.MaskBoundExceeded, match="9 spans, over the bound of 8"):
            m2.learn_mask(misses)
        # Exactly at the bound is fine: drop one varying field.
        at_bound = [page(tok(), ANON, "".join(
            f"<p>v{i}={secrets.token_hex(4)}</p><p>stable {i}</p>\n" for i in range(7)))
            for _ in range(3)]
        assert len(m2.learn_mask(at_bound)) == 8

    def test_a_span_over_64_bytes_fails_rather_than_widening(self):
        wide = [page(tok(), ANON, f"<p>{secrets.token_hex(33)}</p>\n") for _ in range(3)]
        with pytest.raises(m2.MaskBoundExceeded, match="span of 66 bytes"):
            m2.learn_mask(wide)
        fits = [page(tok(), ANON, f"<p>{secrets.token_hex(32)}</p>\n") for _ in range(3)]
        assert max(s.width for s in m2.learn_mask(fits)) == 64

    def test_a_row_may_tighten_the_bound(self):
        misses = [page(tok(), ANON) for _ in range(3)]
        with pytest.raises(m2.MaskBoundExceeded, match="over the bound of 16"):
            m2.learn_mask(misses, max_span_bytes=16)

    def test_a_span_over_the_credential_hash_field_is_never_masked(self):
        # Misses whose credential hashes differ (the server sent each miss
        # with other credentials): the mask would have to cover the field.
        misses = [page(tok(), APP.credential_hash(f"lane={i}", None, None)) for i in range(3)]
        with pytest.raises(m2.MaskBoundExceeded, match="credential-hash field"):
            m2.learn_mask(misses)
        # And a mask that did cover it still does not hide a difference there.
        ref = misses[0]
        start, end = m2.credential_fields(ref)[0]
        covering = [m2.Span(0, len(ref), 8)]
        failures = m2.body_failures(ref, misses[1], covering)
        assert any("credential-hash field" in f for f in failures), failures

    def test_a_wider_bound_is_refused_by_the_ops_themselves(self):
        misses = [page(tok(), ANON) for _ in range(2)]
        with pytest.raises(ValueError, match="at most 8 spans of 64 bytes"):
            m2.learn_mask(misses, max_spans=9)
        with pytest.raises(ValueError):
            m2.learn_mask(misses, max_span_bytes=65)
        with pytest.raises(ValueError):
            m2.body_failures(misses[0], misses[1], [], max_span_bytes=10 ** 6)
        with pytest.raises(ValueError):
            m2.hit_vs_miss(None, "GET", "/fresh", None, [], 3, max_spans=10 ** 6)

    def test_a_credential_field_only_in_a_later_body_is_protected(self):
        # The reference has no field (an error page, say); a later miss or
        # the hit does: nothing about it may be masked.
        bare = b"<html><body><p>tok ABCDEF0123</p></body></html>"
        with_field = page(tok(), OTHER)
        with pytest.raises(m2.MaskBoundExceeded, match="credential-hash field"):
            m2.learn_mask([bare, with_field])
        mask = [m2.Span(0, len(bare), 8)]
        failures = m2.body_failures(bare, with_field, mask)
        assert any("credential-hash field" in f for f in failures), failures

    def test_two_credential_fields_fail_closed(self):
        two = page(tok(), ANON, f"<p>cred:{OTHER}:cred</p>\n")
        with pytest.raises(m2.MaskBoundExceeded, match="2 credential-hash fields"):
            m2.learn_mask([two, two])

    def test_an_insertion_on_the_edge_of_a_span_fails(self):
        misses = [page(tok(), ANON) for _ in range(3)]
        mask = m2.learn_mask(misses)
        token_span = mask[0]
        ref = misses[0]
        for at in (token_span.start, token_span.end):
            hit = ref[:at] + b" Hello, session." + ref[at:]
            assert m2.body_failures(ref, hit, mask), at

    def test_a_masked_span_may_not_grow_on_the_hit(self):
        misses = [page(tok(), ANON) for _ in range(3)]
        mask = m2.learn_mask(misses)
        token_span = mask[0]
        ref = misses[0]
        # Bytes run into the masked token: still the one span, but wider
        # than any miss had it.
        hit = ref[:token_span.end] + b"Hello" + ref[token_span.end:]
        assert m2.body_failures(ref, hit, mask)
        same_width = ref[:token_span.start] + b"F" * 32 + ref[token_span.end:]
        assert m2.body_failures(ref, same_width, mask) == []

    def test_a_random_token_differs_as_one_span(self):
        a, b = page("0" * 32, ANON), page("0F" * 16, ANON)
        diffs = m2.differences(a, b)
        assert len(diffs) == 1 and diffs[0].width == 32

    def test_identical_misses_need_an_identical_hit(self):
        body = b"<html><body>static</body></html>"
        mask = m2.learn_mask([body, body])
        assert mask == []
        assert m2.body_failures(body, body, mask) == []
        assert m2.body_failures(body, b"<html><body>Static</body></html>", mask)

    def test_an_insertion_must_land_in_a_span(self):
        misses = [page(tok(), ANON) for _ in range(2)]
        mask = m2.learn_mask(misses)
        hit = misses[1].replace(b"Some stable", b"Some <b>extra</b> stable")
        assert m2.body_failures(misses[0], hit, mask)


class TestHeaderRule:
    MISS = [("Date", "a"), ("Server", "s"), ("Content-Type", "text/html"),
            ("Cache-Control", "max-age=30"), ("Expires", "Thu, 01 Jan 2026 00:00:30 GMT"),
            ("ETag", '"x"'), ("X-T", "1"), ("Content-Length", "10")]

    def hit(self, **change) -> HeaderLines:
        h = [(n, v) for n, v in self.MISS if n not in ("ETag", "Date", "Server")]
        h += [("Date", "b"), ("Server", "s2"), ("Age", "3")]
        for name, value in change.items():
            name = name.replace("_", "-")
            h = [(n, v) for n, v in h if n.lower() != name.lower()]
            if value is not None:
                h += value if isinstance(value, list) else [(name, value)]
        return h

    def test_the_rule_holds(self):
        assert m2.header_failures(self.MISS, self.hit()) == []

    @pytest.mark.parametrize("change, error", [
        ({"Age": None}, "0 Age lines"),
        ({"ETag": '"x"'}, "carries etag"),
        ({"Set_Cookie": "a=b"}, "carries set-cookie"),
        ({"Server": None}, "compared by presence"),
        ({"Expires": "Thu, 01 Jan 2026 00:01:00 GMT"}, "not the storing miss"),
        ({"X_T": [("X-T", "1"), ("X-T", "1")]}, "only on the hit [('x-t', '1')]"),
        ({"Cache_Control": "max-age=60"}, "header lines differ"),
    ])
    def test_a_difference_fails(self, change, error):
        failures = m2.header_failures(self.MISS, self.hit(**change))
        assert any(error in f for f in failures), failures


# ---------------------------------------------------------------------------
# The provider fake


def _classify(headers: HeaderLines) -> str:
    ua = " ".join(v for n, v in headers if n.lower() == "user-agent")
    return "c3" if APP.token_matches(ua, "GPTBot") else "c4"


def _anonymous(headers: HeaderLines) -> bool:
    if any(n.lower() in ("authorization", "proxy-authorization") for n, _ in headers):
        return False
    for n, v in headers:
        if n.lower() == "cookie":
            for part in v.split(";"):
                if part.strip().partition("=")[0] not in ("_ga", "_gid"):
                    return False
    return True


class CachingFakeProvider(Provider):
    """A server port that serves stored HTML, in front of the real app."""

    port = "apache"

    def __init__(self, defects=()) -> None:
        self.defects = set(defects)
        self.origin = adv.AdversarialOrigin()
        self.calls: List[str] = []

    def close(self) -> None:
        self.origin.stop()

    # ---- Provider

    def setup(self, row_id: str, live: dict, bodies: Dict[str, str]):
        self.calls.append("setup")
        self.origin.reset()
        self.kind = live["origin"]["kind"]
        self.vhost = dict(live.get("vhost", {}))
        self.vhost.setdefault("credentialed", "anonymous-only")
        self.store: Dict[str, dict] = {}
        self.purges = 0
        self.stats: Dict[str, int] = {}
        self.static_requests: List[HeaderLines] = []
        return {"mode", "agent_optimize", "origin.app", "origin.kind"} | set(
            live.get("vhost", {}))

    def teardown(self) -> None:
        self.calls.append("teardown")

    def settle(self) -> None:
        pass

    def _count(self, name: str, n: int = 1) -> None:
        self.stats[name] = self.stats.get(name, 0) + n

    def _rewrite(self, body: bytes) -> bytes:
        if "wide_rewrite" in self.defects:
            stamp = "".join(f"<i>{secrets.token_hex(3)}</i><b>{i}</b>" for i in range(9))
        else:
            stamp = f'<meta name="lane-nonce" content="{secrets.token_hex(8)}">'
        at = body.find(b"<head>")
        at = at + len(b"<head>") if at >= 0 else 0
        return body[:at] + stamp.encode() + body[at:]

    def _from_origin(self, method: str, path: str, headers: HeaderLines) -> Response:
        if self.kind == "static":
            self.static_requests.append(list(headers))
            name = path.split("?")[0].lstrip("/")
            with open(os.path.join(adv.STATIC_DIR, name), "rb") as f:
                body = f.read()
            return Response(200, [("Content-Type", "text/html"), ("ETag", '"s1"'),
                                  ("Last-Modified", "Mon, 02 Mar 2026 10:00:00 GMT"),
                                  ("Content-Length", str(len(body)))], body)
        if "cred_varies" in self.defects:
            headers = list(headers) + [("X-Test-User", secrets.token_hex(4))]
        return conf.send_raw(self.origin.address, self.origin.port, method, path,
                             "www.example.test", headers)

    def request(self, method, path, host, headers, process=None) -> Response:
        self.calls.append(f"request {method} {path}")
        self._count(f"daemon_html_agent_class_{_classify(headers)}",
                    2 if "class_twice" in self.defects else 1)
        anonymous = _anonymous(headers) or "leak_cookie" in self.defects
        entry = self.store.get(path)
        if (entry is not None and "cross_group_leak" in self.defects
                and entry["purges"] < self.purges):
            # An entry from before the last purge (which did nothing) is
            # served to anyone.
            anonymous = True
        if (entry is not None and anonymous and "never_hits" not in self.defects
                and (entry["anonymous"] or self.vhost["credentialed"] == "explicit-public")):
            body = self._rewrite(entry["body"])
            lines = [(n, v) for n, v in entry["headers"]]
            lines += [("Content-Length", str(len(body))), ("Age", "1"),
                      ("Date", "now"), ("Server", "fake")]
            if "hit_keeps_etag" in self.defects:
                lines.append(("ETag", '"s1"'))
            return Response(200, lines, b"" if method == "HEAD" else body)
        r = self._from_origin(method, path, headers)
        body = self._rewrite(r.body)
        kept = [(n, v) for n, v in r.headers
                if n.lower() not in ("content-length", "date", "server", "connection")]
        cc = ", ".join(v for n, v in r.headers if n.lower() == "cache-control")
        # As the store does: never a URL with a query, never a response that
        # sets a cookie or says no-store.
        storable = (method == "GET" and r.status == 200 and "no-store" not in cc
                    and "?" not in path
                    and not any(n.lower() == "set-cookie" for n, _ in r.headers))
        public_opt_in = self.vhost["credentialed"] == "explicit-public" and "public" in cc
        authorization = any(n.lower() == "authorization" for n, _ in headers)
        if storable and (anonymous or (public_opt_in and (
                not authorization or "stores_authorization" in self.defects))):
            stored = r.body
            if "hit_replays_other" in self.defects:
                # The entry another client's request stored: the same page,
                # minted for that client's cookie.
                stored = self._from_origin(method, path, list(headers) + [
                    ("Cookie", "session=c3c3c3c3c3c3c3c3")]).body
            self.store[path] = {
                "purges": self.purges,
                "body": stored,
                "anonymous": anonymous,
                "headers": [(n, v) for n, v in kept
                            if n.lower() not in ("etag", "last-modified", "set-cookie")],
            }
        lines = kept + [("Content-Length", str(len(body))), ("Date", "now"), ("Server", "fake")]
        return Response(r.status, lines, b"" if method == "HEAD" else body)

    def stored_entry(self, path, host) -> Optional[StoredEntry]:
        return StoredEntry(60) if path in self.store else None

    def counters(self) -> Dict[str, int]:
        return dict(self.stats)

    def origin_requests(self) -> List[HeaderLines]:
        if "stuck_origin_log" in self.defects:
            return []
        return self.origin.requests() + list(self.static_requests)

    def markdown_ready(self, path, host) -> bool:
        return False

    def purge_url(self, url, form) -> None:
        self.calls.append(f"purge_url {url}")
        self.purges += 1
        if "purge_noop" not in self.defects:
            self.store.pop(url, None)

    def purge_global(self, via) -> None:
        self.store.clear()

    def set_origin_body(self, body):
        raise ProviderUnsupported("the adversarial origin has no row body")

    def hold_origin(self):
        raise ProviderUnsupported("use release_slow")

    def release_origin(self):
        raise ProviderUnsupported("use release_slow")

    def set_mode(self, mode):
        self.calls.append(f"set_mode {mode}")

    def held_requests(self):
        return []

    def process_ids(self):
        return {}

    def origin_fail(self, path, status):
        self.origin.fail(path, status)

    def release_slow(self, sticky):
        self.origin.release_slow(sticky)

    def set_vhost(self, knobs):
        self.calls.append(f"set_vhost {sorted(knobs.items())}")
        self.vhost.update(knobs)


@pytest.fixture
def make_provider():
    made = []

    def make(defects=()):
        p = CachingFakeProvider(defects)
        made.append(p)
        return p
    yield make
    for p in made:
        p.close()


def runnable(row_id: str) -> dict:
    """A pending row of the file as the core would run it once its ports
    serve cached HTML: the mode a row may name today stands in, which the
    fake does not read."""
    row = copy.deepcopy(ALL_ROWS[row_id])
    row.pop("pending", None)
    row["live"]["mode"] = "serve-variants"
    return row


def run(row: dict, provider: Provider) -> conf.RowRunner:
    runner = conf.RowRunner(provider, row, BODIES, sleep=lambda s: None)
    runner.run()
    return runner


# ---------------------------------------------------------------------------
# The ops through the runner core


class TestHitVsMissOp:
    @pytest.mark.parametrize("row_id", [
        "live-m2-differential-hit-vs-miss-proxy",
        "live-m2-differential-hit-vs-miss-cgi",
        "live-m2-differential-hit-vs-miss-static",
    ])
    def test_the_files_rows_pass_on_a_well_behaved_provider(self, make_provider, row_id):
        row = runnable(row_id)
        assert conf.validate_row(row, BODIES) == []
        runner = run(row, make_provider())
        assert runner.failures == []
        records = [r for rs in runner.hit_vs_miss.values() for r in rs]
        assert len(records) == len(row["live"]["steps"])
        assert all(r.rounds == 3 for r in records)
        # Every adversarial page carries a fresh token, and the rewriter a
        # nonce: the mask learned them (and /fresh's request counter); the
        # static page has only the nonce.
        for r in records:
            want = 1 if r.path == "/static.html" else 3 if r.path == "/fresh" else 2
            assert len(r.mask) == want, (r.path, r.mask)

    def test_each_round_purges_misses_then_hits(self, make_provider):
        p = make_provider()
        runner = run(runnable("live-m2-differential-hit-vs-miss-proxy"), p)
        assert runner.failures == []
        first = p.calls[1:7]
        assert first == ["purge_url /fresh", "request GET /fresh", "request GET /fresh",
                         "purge_url /fresh", "request GET /fresh", "request GET /fresh"]

    def test_a_provider_that_never_hits_fails(self, make_provider):
        runner = run(runnable("live-m2-differential-hit-vs-miss-proxy"),
                     make_provider({"never_hits"}))
        assert any("no hit to compare" in f for f in runner.failures), runner.failures

    def test_an_over_wide_rewrite_fails_rather_than_widening(self, make_provider):
        runner = run(runnable("live-m2-differential-hit-vs-miss-proxy"),
                     make_provider({"wide_rewrite"}))
        assert runner.failures
        assert all("over the bound of 8" in f for f in runner.failures), runner.failures

    def test_misses_minted_for_other_credentials_fail(self, make_provider):
        runner = run(runnable("live-m2-differential-hit-vs-miss-proxy"),
                     make_provider({"cred_varies"}))
        assert runner.failures
        assert all("credential-hash field" in f for f in runner.failures), runner.failures

    def test_a_hit_that_keeps_the_validator_fails(self, make_provider):
        runner = run(runnable("live-m2-differential-hit-vs-miss-static"),
                     make_provider({"hit_keeps_etag"}))
        assert any("carries etag" in f for f in runner.failures), runner.failures

    def test_a_cookie_greeting_leak_fails_the_differential(self, make_provider):
        # /me stored from a cookie-bearing request and handed to anonymous
        # ones: every miss greets the guest, a hit greets the session.
        p = make_provider({"leak_cookie"})
        p.setup("x", {"origin": {"app": "adversarial", "kind": "proxy"}}, BODIES)
        headers = [("User-Agent", GPTBOT)]
        misses = []
        for _ in range(3):
            p.purge_url("/me", "PURGE")
            misses.append(p.request("GET", "/me", None, headers).body)
        mask = m2.learn_mask(misses)
        p.purge_url("/me", "PURGE")
        p.request("GET", "/me", None, headers + [("Cookie", "session=a1a1a1a1a1a1a1a1")])
        hit = p.request("GET", "/me", None, headers)
        failures = m2.body_failures(misses[0], hit.body, mask)
        assert any("credential-hash field" in f for f in failures), failures
        assert any("session=a1a1" in f for f in failures), failures

    def test_a_hit_minted_for_another_cookie_fails_the_op(self, make_provider):
        # The cookie-greeting leak end to end through the op: the entry was
        # stored from another client's cookie-bearing response, so each hit
        # greets that client and carries its credential hash.
        row = {"id": "leak", "runners": ["live"], "why": "t", "live": {
            "mode": "serve-variants", "agent_optimize": True,
            "origin": {"app": "adversarial", "kind": "proxy"},
            "steps": [{"request": {"method": "GET", "path": "/me",
                                   "headers": [["User-Agent", GPTBOT]]},
                       "expect": {"hit_vs_miss": {"pairs": 3, "max_spans": 8,
                                                  "max_span_bytes": 64}}}]}}
        assert run(row, make_provider()).failures == []
        failures = run(row, make_provider({"hit_replays_other"})).failures
        assert any("credential-hash field" in f for f in failures), failures
        assert any("outside the learned mask" in f and "session=c3c3" in f
                   for f in failures), failures

    def test_the_wait_crosses_into_the_next_second(self):
        slept = []
        m2.wait_past_second(slept.append, lambda: 100.75)
        assert slept == [pytest.approx(0.35)]


class TestTokenBindingOp:
    ROW = "live-m2-token-binding-matrix"

    def test_the_files_row_passes_and_labels_the_residuals(self, make_provider):
        row = runnable(self.ROW)
        assert conf.validate_row(row, BODIES) == []
        p = make_provider()
        runner = run(row, p)
        assert runner.failures == []
        cells = runner.token_binding[0]
        spec = row["live"]["steps"][0]["expect"]["token_binding"]
        assert len(cells) == (len(spec["paths"]) * len(spec["identities"]) ** 2
                              * len(spec["credentialed"]))
        verdicts = {c.verdict for c in cells}
        assert "anonymous-class" in verdicts
        assert spec["allowed"][0]["label"] in verdicts
        labelled = [c for c in cells if c.verdict == spec["allowed"][0]["label"]]
        assert {(c.path, c.credentialed) for c in labelled} == {("/public-me", "explicit-public")}
        assert any(c.shared for c in cells)
        assert [c for c in p.calls if c.startswith("set_vhost")] == [
            "set_vhost [('credentialed', 'anonymous-only')]",
            "set_vhost [('credentialed', 'explicit-public')]"]

    def test_a_planted_cross_identity_body_fails(self, make_provider):
        # Cookies ignored by the store and the lookup: a body minted for
        # cookie A is handed to cookie B, to Authorization A and to the
        # anonymous request.
        runner = run(runnable(self.ROW), make_provider({"leak_cookie"}))
        bad = [f for f in runner.failures if "another identity's credential hash" in f]
        assert bad, runner.failures
        assert any("/me: cookie_a stores, cookie_b requests" in f for f in bad), bad
        assert any("anonymous-only /me: cookie_a stores, anonymous requests" in f
                   and "stored for cookie_a" in f for f in bad), bad

    def test_a_matrix_that_never_shares_fails(self, make_provider):
        runner = run(runnable(self.ROW), make_provider({"never_hits"}))
        assert any("exercised nothing" in f for f in runner.failures), runner.failures

    def test_a_stuck_origin_log_is_no_evidence_of_a_hit(self, make_provider):
        runner = run(runnable(self.ROW), make_provider({"never_hits", "stuck_origin_log"}))
        assert sum("exercised nothing" in f for f in runner.failures) == 2, runner.failures
        # Replay evidence is the origin token, so a provider without a
        # request log still runs the matrix.
        assert run(runnable(self.ROW), make_provider({"stuck_origin_log"})).failures == []

    def test_each_cell_requests_the_page_itself_after_a_purge(self, make_provider):
        # A URL with a query is never stored, so the cells use the page's
        # own URL and a purge between storing identities.
        p = make_provider()
        assert run(runnable(self.ROW), p).failures == []
        requests = [c for c in p.calls if c.startswith("request")]
        assert not any("?" in c for c in requests)
        purges = [c for c in p.calls if c.startswith("purge_url")]
        assert len(purges) == 2 * 5 * 6

    def test_a_replay_across_groups_after_a_purge_that_did_nothing_fails(self, make_provider):
        # The purge leaves the entry, and only an entry from an earlier
        # group is handed to a credentialed request: inside each group the
        # server behaves, so only the matrix-wide token map sees it.
        assert run(runnable(self.ROW), make_provider({"purge_noop"})).failures == []
        runner = run(runnable(self.ROW), make_provider({"purge_noop", "cross_group_leak"}))
        bad = runner.failures
        assert bad and all("answered with the body stored for" in f for f in bad), bad
        assert any("/me: cookie_a stores (its own request): answered with the body stored "
                   "for anonymous" in f for f in bad), bad

    def test_an_authorization_request_stored_under_the_opt_in_fails(self, make_provider):
        runner = run(runnable(self.ROW), make_provider({"stores_authorization"}))
        assert any("explicit-public /public-me: authorization_a stores, anonymous requests"
                   in f for f in runner.failures), runner.failures
        # /bearer is public too: the same defect stores it.
        assert all(("explicit-public /public-me:" in f or "explicit-public /bearer:" in f)
                   and "stored for authorization_a" in f for f in runner.failures), runner.failures

    def test_a_page_that_must_share_and_never_does_fails(self, make_provider):
        spec_row = runnable(self.ROW)
        spec = spec_row["live"]["steps"][0]["expect"]["token_binding"]
        p = make_provider()
        real = p.request

        def no_ga_hits(method, path, host, headers, process=None):
            if path == "/ga-page":
                p.store.pop(path, None)
            return real(method, path, host, headers, process)
        p.request = no_ga_hits
        failures = run(spec_row, p).failures
        assert sorted(failures) == sorted(
            f"live-m2-token-binding-matrix step 0: {c} /ga-page: no request was answered "
            "from the cache" for c in spec["credentialed"])

    def test_the_expected_hash_matches_the_origins(self):
        o = adv.AdversarialOrigin()
        try:
            for name, lines in m2.IDENTITIES.items():
                r = conf.send_raw(o.address, o.port, "GET", "/ga-page", "h", lines)
                _, cred = APP.parse_markers(r.body)
                assert cred == m2.expected_credential_hash(lines), name
        finally:
            o.stop()


class ClassFake(conf.Provider):
    """Only what the class op reads: a counter per class, one request."""

    port = "nginx"

    def __init__(self, twice=False):
        self.twice = twice
        self.stats: Dict[str, int] = {}
        self.seen: List[HeaderLines] = []

    def setup(self, row_id, live, bodies):
        return {"mode", "agent_optimize", "origin.status", "origin.headers", "origin.body_ref",
                "error_page"}

    def request(self, method, path, host, headers, process=None):
        self.seen.append(list(headers))
        name = f"daemon_html_agent_class_{_classify(headers)}"
        self.stats[name] = self.stats.get(name, 0) + (2 if self.twice else 1)
        return Response(200, [("Content-Type", "text/html"),
                              ("X-Lane-Rerouted", "error_page")], b"<html></html>")

    def counters(self):
        return dict(self.stats)

    def origin_requests(self):
        return list(self.seen)

    def settle(self): pass
    def teardown(self): pass
    def stored_entry(self, path, host): return None
    def markdown_ready(self, path, host): return False
    def purge_url(self, url, form): pass
    def purge_global(self, via): pass
    def set_origin_body(self, body): pass
    def hold_origin(self): pass
    def release_origin(self): pass
    def set_mode(self, mode): pass
    def held_requests(self): return []
    def process_ids(self): return {}


class TestAgentClassOnce:
    ROW = "live-m2-class-once-error-page"

    def test_the_files_row_runs_on_nginx_only(self):
        row = ALL_ROWS[self.ROW]
        assert "pending" not in row and row["ports"] == ["nginx"]
        assert conf.validate_row(row, BODIES) == []

    def test_once_passes(self):
        assert conf.run_row(ClassFake(), ALL_ROWS[self.ROW], BODIES) == []

    def test_a_request_classified_twice_fails(self):
        failures = conf.run_row(ClassFake(twice=True), ALL_ROWS[self.ROW], BODIES)
        assert any("daemon_html_agent_class_c3 moved by 2, expected 1" in f for f in failures)
        assert any("daemon_html_agent_class_c4 moved by 2, expected 1" in f for f in failures)

    def test_another_class_fails(self):
        assert m2.agent_class_once_failures({"c3": 0}, {"c4": 1}, "c3") == [
            "daemon_html_agent_class_c3 moved by 0, expected 1 (classified once, as c3)",
            "daemon_html_agent_class_c4 moved by 1, expected 0 (classified once, as c3)"]


class TestOriginRequestsDelta:
    def row(self, delta):
        return {"id": "s", "runners": ["live"], "why": "t", "live": {
            "mode": "serve-variants", "agent_optimize": True,
            "origin": {"app": "adversarial", "kind": "proxy"},
            "steps": [{"request": {"method": "GET", "path": "/fresh", "headers": []},
                       "expect": {"origin_requests_delta": delta}}]}}

    def test_counts_what_the_origin_received(self, make_provider):
        assert run(self.row(1), make_provider()).failures == []
        failures = run(self.row(0), make_provider()).failures
        assert failures == ["s step 0: the origin received 1 requests, expected 0"]


CASES_TEST_CC = os.path.join(
    os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(
        __file__))))), "test", "pagespeed", "system", "daemon_html_conformance_cases_test.cc")


def _cc_set(text: str, name: str) -> set:
    import re
    m = re.search(r"const StringSet " + name + r" = \{(.*?)\};", text, re.S)
    return set(re.findall(r'"([^"]+)"', m.group(1)))


class TestSchemaParity:
    """The C++ schema check and this runner agree on what a row that runs
    today may name."""

    def test_the_sets_match(self):
        # A data dependency under bazel; the source tree otherwise.
        assert os.path.exists(CASES_TEST_CC), CASES_TEST_CC
        with open(CASES_TEST_CC, encoding="utf-8") as f:
            text = f.read()
        # Every key a row may name today is the runner's; the keys of the
        # serving-cached-HTML rows (the M2 additions, allowed on a pending
        # row) the runner acts on are a subset of the schema's: the ones a
        # port still has to build (nginx's async read, the cross-lane
        # harness) are left out until it does.
        for base, m2_set, runner in (("kVhostKnobs", "kVhostKnobsM2", conf.VHOST_KNOBS),
                                     ("kLiveOps", "kLiveOpsM2", conf.OPS),
                                     ("kLiveExpectKeys", "kLiveExpectKeysM2",
                                      conf.EXPECT_KEYS)):
            assert _cc_set(text, base) <= set(runner), base
            assert set(runner) <= _cc_set(text, base) | _cc_set(text, m2_set), base
        assert _cc_set(text, "kOriginKeys") == set(conf.ORIGIN_KEYS)
        assert _cc_set(text, "kOriginAppKinds") == set(conf.ORIGIN_KINDS)


class TestValidation:
    def op_row(self, expect, **step):
        s = {"request": {"method": "GET", "path": "/fresh", "headers": []}, "expect": expect}
        s.update(step)
        return {"id": "v", "runners": ["live"], "why": "t", "live": {
            "mode": "serve-variants", "agent_optimize": True,
            "origin": {"app": "adversarial", "kind": "proxy"}, "steps": [s]}}

    HVM = {"pairs": 3, "max_spans": 8, "max_span_bytes": 64}

    @pytest.mark.parametrize("change, error", [
        ({"max_spans": 9}, "max_spans is 1 to 8"),
        ({"max_span_bytes": 65}, "max_span_bytes is 1 to 64"),
        ({"pairs": 1}, "at least 2 pairs"),
    ])
    def test_the_bound_cannot_be_widened(self, change, error):
        spec = dict(self.HVM, **change)
        errors = conf.validate_row(self.op_row({"hit_vs_miss": spec}), BODIES)
        assert any(error in e for e in errors), errors

    def test_an_op_step_names_nothing_else(self):
        errors = conf.validate_row(self.op_row({"hit_vs_miss": self.HVM, "status": 200}), BODIES)
        assert any("the step names nothing else" in e for e in errors), errors
        errors = conf.validate_row(
            self.op_row({"hit_vs_miss": self.HVM}, pre=[{"sleep_s": {"s": 1}}]), BODIES)
        assert any("the step names nothing else" in e for e in errors), errors

    def test_the_origin_kind_is_checked(self):
        row = self.op_row({"origin_requests_delta": 0})
        row["live"]["origin"]["kind"] = "fastcgi"
        assert any("a kind of cgi, proxy, static" in e for e in conf.validate_row(row, BODIES))

    def test_token_binding_names_known_identities(self):
        spec = copy.deepcopy(
            ALL_ROWS["live-m2-token-binding-matrix"]["live"]["steps"][0]["expect"]["token_binding"])
        spec["identities"].append("root")
        errors = conf.validate_row(self.op_row({"token_binding": spec}), BODIES)
        assert any("identities are of" in e for e in errors), errors

    @pytest.mark.parametrize("op, error", [
        ({"origin_fail": {"path": "/swr"}}, "origin_fail names path and status"),
        ({"release_slow": {"sticky": True, "x": 1}}, "release_slow takes only sticky"),
        ({"set_vhost": {"colour": "red"}}, "unknown step 0 set_vhost key colour"),
    ])
    def test_the_origin_ops_are_checked(self, op, error):
        row = self.op_row({"origin_requests_delta": 0}, pre=[op])
        assert any(error in e for e in conf.validate_row(row, BODIES))

    def test_the_origin_ops_reach_the_provider(self, make_provider):
        p = make_provider()
        row = self.op_row({"status": 503, "origin_requests_delta": 1},
                          pre=[{"origin_fail": {"path": "/fresh", "status": 503}},
                               {"release_slow": {"sticky": True}},
                               {"set_vhost": {"credentialed": "explicit-public"}}])
        assert run(row, p).failures == []
        assert p.vhost["credentialed"] == "explicit-public"
        assert p.origin.state.open_paths == {"/slow"}

    def test_an_op_the_provider_cannot_run_fails_the_row(self, make_provider):
        p = make_provider()
        p.origin_fail = conf.Provider.origin_fail.__get__(p)
        row = self.op_row({"status": 200}, pre=[{"origin_fail": {"path": "/x", "status": 500}}])
        assert run(row, p).failures == [
            "v step 0: provider cannot run the step: no adversarial origin"]

    def test_a_provider_without_the_knobs_fails_the_row(self):
        row = self.op_row({"status": 200}, pre=[{"origin_fail": {"path": "/x", "status": 500}}])
        failures = conf.run_row(ClassFake(), row, BODIES)
        assert failures == ["v: the provider did not apply origin.app, origin.kind"]


# ---------------------------------------------------------------------------
# The adversarial origin harness


@pytest.fixture
def origin():
    o = adv.AdversarialOrigin(slow_timeout=10)
    yield o
    o.stop()


class TestAdversarialOrigin:
    def test_records_every_request_but_the_control_ones(self, origin):
        conf.send_raw(origin.address, origin.port, "GET", "/fresh?x=1", "h", [("X-A", "1")])
        conf.send_raw(origin.address, origin.port, "GET", "/_control/requests", "h", [])
        assert origin.request_lines() == [("GET", "/fresh?x=1")]
        assert ("X-A", "1") in origin.requests()[0]
        assert origin.counts() == {"/fresh": 1}
        origin.reset()
        assert origin.requests() == [] and origin.counts() == {}

    def test_fail_forces_a_status(self, origin):
        origin.fail("/fresh", 500)
        assert conf.send_raw(origin.address, origin.port, "GET", "/fresh", "h", []).status == 500
        origin.fail("/fresh", 0)
        assert conf.send_raw(origin.address, origin.port, "GET", "/fresh", "h", []).status == 200
        with pytest.raises(ValueError):
            origin.fail("fresh", 500)

    def test_release_slow_lets_a_held_request_go(self, origin):
        got = {}
        t = threading.Thread(target=lambda: got.update(r=conf.send_raw(
            origin.address, origin.port, "GET", "/slow", "h", [])))
        t.start()
        deadline = time.monotonic() + 5
        while origin.waiting() == 0 and time.monotonic() < deadline:
            time.sleep(0.01)
        assert origin.waiting() == 1
        origin.release_slow()
        t.join(5)
        assert got["r"].status == 200 and b"slow:released:slow" in got["r"].body

    def test_the_client_drives_a_running_app(self, origin):
        client = adv.AdversarialOriginClient(origin.address, origin.port)
        conf.send_raw(origin.address, origin.port, "GET", "/fresh", "h", [])
        assert client.request_total() == 1
        assert len(client.origin_requests()) == 1
        client.fail("/fresh", 503)
        assert conf.send_raw(origin.address, origin.port, "GET", "/fresh", "h", []).status == 503
        client.release_slow(sticky=True)
        assert origin.state.open_paths == {"/slow"}
        assert client.waiting() == 0
        client.reset()
        assert client.counts() == {}


class TestApacheOriginKinds:
    def test_proxy(self, tmp_path):
        k = adv.apache_origin("proxy", "127.0.0.1", 8099, str(tmp_path))
        assert k.directives[-2:] == ['ProxyPass "/" "http://127.0.0.1:8099/"',
                                     'ProxyPassReverse "/" "http://127.0.0.1:8099/"']
        assert 'ProxyPass "/pagespeed_admin" "!"' in k.directives
        assert set(k.modules) == {"proxy", "proxy_http"}

    def test_static_copies_the_pages(self, tmp_path):
        k = adv.apache_origin("static", "127.0.0.1", 8099, str(tmp_path))
        assert sorted(os.listdir(k.root)) == sorted(os.listdir(adv.STATIC_DIR))
        assert k.directives[0] == f'DocumentRoot "{k.root}"'
        assert "    Options +Includes" in k.directives

    def test_static_logs_what_the_document_root_answered(self, tmp_path):
        k = adv.apache_origin("static", "127.0.0.1", 8099, str(tmp_path))
        assert k.request_log and os.path.exists(k.request_log)
        assert f'CustomLog "{k.request_log}" {adv.STATIC_LOG_FORMAT}' in k.directives
        with open(k.request_log, "w") as f:
            f.write("GET /static.html -\nPURGE /static.html -\n"
                    "GET /pagespeed_admin/cache -\nGET /static.html?x=1 default-handler\n")
        assert adv.read_static_requests(k.request_log) == [
            ("GET", "/static.html", "-"), ("GET", "/static.html?x=1", "default-handler")]

    def test_static_origin_requests_leave_out_answers_from_the_cache(self, tmp_path):
        k = adv.apache_origin("static", "127.0.0.1", 8099, str(tmp_path))
        assert f"%{{{adv.SERVED_FROM_CACHE_NOTE}}}n" in "\n".join(k.directives)
        with open(k.request_log, "w") as f:
            f.write("GET /static.html - -\nGET /static.html - 1\nPURGE /static.html - -\n"
                    "GET /pagespeed_admin/cache - -\nHEAD /ssi-literal.shtml - -\n")
        assert adv.read_static_origin_requests(k.request_log) == [
            ("GET", "/static.html"), ("HEAD", "/ssi-literal.shtml")]

    def test_cgi_leaves_the_servers_paths_alone(self, tmp_path):
        k = adv.apache_origin("cgi", "127.0.0.1", 8099, str(tmp_path))
        alias = k.directives[0]
        assert alias.startswith('ScriptAliasMatch "^(/(?!pagespeed_admin)')
        assert "CGIPassAuth On" in "\n".join(k.directives)

    def test_unknown_kind(self, tmp_path):
        with pytest.raises(ValueError):
            adv.apache_origin("fastcgi", "127.0.0.1", 1, str(tmp_path))

    def _cgi(self, shim, method, path, query="", headers=(), body=b""):
        env = {"PATH": os.environ.get("PATH", ""), "REQUEST_METHOD": method,
               "PATH_INFO": path, "QUERY_STRING": query, "HTTP_HOST": "www.example.test",
               "GATEWAY_INTERFACE": "CGI/1.1"}
        for n, v in headers:
            env["HTTP_" + n.upper().replace("-", "_")] = v
        if body:
            env["CONTENT_LENGTH"] = str(len(body))
        out = subprocess.run([sys.executable, shim], input=body, env=env,
                             capture_output=True, timeout=30, check=True).stdout
        head, _, rest = out.partition(b"\r\n\r\n")
        lines = head.decode("latin-1").split("\r\n")
        return lines[0], [tuple(x.split(": ", 1)) for x in lines[1:]], rest

    def test_the_cgi_shim_forwards_to_the_app(self, origin, tmp_path):
        k = adv.apache_origin("cgi", origin.address, origin.port, str(tmp_path))
        shim = os.path.join(k.root, "origin.cgi")
        assert os.access(shim, os.X_OK)
        status, headers, body = self._cgi(shim, "GET", "/fresh", "a=1",
                                          [("Authorization", "Bearer x")])
        assert status == "Status: 200 OK"
        assert ("Cache-Control", "max-age=30") in headers
        _, cred = APP.parse_markers(body)
        assert cred == APP.credential_hash(None, "Bearer x", None)
        assert origin.request_lines() == [("GET", "/fresh?a=1")]
        status, headers, _ = self._cgi(shim, "POST", "/item", body=b"x=1")
        assert status == "Status: 303 See Other"
        assert ("Location", "/fresh") in headers


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))


# ---------------------------------------------------------------------------
# The expect keys and ops for serving stored pages, against a port that
# serves them (ServeFake): a hit replays the stored bytes and moves
# daemon_html_served_html; a read of the stored page can be held, and the
# port turns a read away once read_queue_capacity are pending.


class ServeFake(Provider):
    port = "nginx"
    read_queue_capacity = 4

    def __init__(self, defects=()) -> None:
        self.defects = set(defects)

    def setup(self, row_id, live, bodies):
        self.store: Dict[str, Response] = {}
        self.stats: Dict[str, int] = {}
        self.origin_log: List[HeaderLines] = []
        self.log: List[str] = []
        self.lock = threading.Lock()
        self.gate = threading.Event()
        self.gate.set()
        self.held = False
        self.pending = 0
        self.purges = 0
        self.protected: Optional[str] = None
        return {"mode", "agent_optimize", "origin.app", "origin.kind"} | set(
            live.get("vhost", {}))

    def teardown(self):
        self.gate.set()

    def settle(self):
        pass

    def _count(self, name, n=1):
        with self.lock:
            self.stats[name] = self.stats.get(name, 0) + n

    def request(self, method, path, host, headers, process=None) -> Response:
        if self.protected:
            return Response(403, [("Content-Type", "text/html")], b"denied")
        if method == "GET":
            with self.lock:
                full = self.held and self.pending >= self.read_queue_capacity
                if full and "queue_never_full" not in self.defects:
                    self.stats["daemon_html_read_queue_full"] = self.stats.get(
                        "daemon_html_read_queue_full", 0) + 1
                waits = self.held and not full
                if waits:
                    self.pending += 1
                seq = self.purges
                # The read sees the entry as it was when it started.
                entry = None if (self.held and full) else self.store.get(path)
            if waits:
                self.gate.wait(30)
                with self.lock:
                    self.pending -= 1
            if entry is not None and seq != self.purges and "read_ignores_purge" not in self.defects:
                entry = None
            if entry is not None and "never_hits" not in self.defects:
                if "counts_no_hit" not in self.defects:
                    self._count("daemon_html_served_html")
                body = entry.body
                if "hit_body_differs" in self.defects:
                    body = body.replace(b"<p id=t>", b"<p id=t> ")
                lines = list(entry.headers) + [("Age", "3")]
                if "hit_expires_differs" in self.defects:
                    lines = [(n, v) for n, v in lines if n != "Expires"] + [
                        ("Expires", "Thu, 01 Jan 2099 00:00:00 GMT")]
                return Response(200, lines, body)
        self.origin_log.append(list(headers))
        cred = m2.expected_credential_hash(headers)
        mark = b'<p id="t">' if "rewriter_off" in self.defects else b"<p id=t>"
        body = mark + b"origin-token:" + secrets.token_hex(16).upper().encode() + \
            b":origin-token cred:" + cred.encode() + b":cred"
        lines = [("Content-Type", "text/html"), ("Cache-Control", "max-age=60"),
                 ("Expires", "Thu, 01 Jan 2037 00:00:00 GMT")]
        r = Response(200, lines, body)
        if method == "GET":
            self.store[path] = r
        if any(n.lower() == "x-forwarded-proto" for n, _ in headers):
            self.log.append("warning: RespectXForwardedProto is off")
        return r

    def stored_entry(self, path, host):
        return StoredEntry(60) if path in self.store else None

    def counters(self):
        with self.lock:
            return dict(self.stats)

    def origin_requests(self):
        return list(self.origin_log)

    def markdown_ready(self, path, host):
        return False

    def purge_url(self, url, form):
        with self.lock:
            self.purges += 1
        self.store.pop(url, None)

    def purge_global(self, via):
        self.store.clear()

    def set_origin_body(self, body):
        raise ProviderUnsupported("adversarial")

    def hold_origin(self):
        raise ProviderUnsupported("adversarial")

    def release_origin(self):
        raise ProviderUnsupported("adversarial")

    def set_mode(self, mode):
        pass

    def held_requests(self):
        return []

    def process_ids(self):
        return {}

    def protect(self, variant):
        self.protected = variant if variant == "deny" else None
        if "reload_resets_counters" in self.defects:
            with self.lock:
                self.stats = {}

    def hold_serve_reads(self, on):
        self.held = on
        if on:
            self.gate.clear()
        else:
            self.gate.set()

    def serve_reads_pending(self):
        with self.lock:
            return self.pending

    def request_aborted(self, method, path, host, headers, after_ms, process=None):
        return "answers_first" not in self.defects

    def log_lines(self):
        return list(self.log)


GET_FRESH = {"method": "GET", "path": "/fresh", "headers": [["User-Agent", GPTBOT]]}


def serve_row(steps, ports=("nginx",)) -> dict:
    return {"id": "serve", "runners": ["live"], "why": "t", "ports": list(ports), "live": {
        "mode": "serve-cached-html", "agent_optimize": True,
        "origin": {"app": "adversarial", "kind": "proxy"}, "steps": steps}}


WARM = {"request": GET_FRESH, "expect": {"status": 200, "origin_requests_delta": 1,
                                         "stored": True}}


def serve_run(steps, defects=()) -> List[str]:
    return conf.run_row(ServeFake(defects), serve_row(steps), BODIES, sleep=lambda s: None)


class TestServeKeys:
    """The keys a port that reads stored pages off its event loop adds: the
    held-read ops, the aborted request, and the hit read around the request
    alone."""

    def test_a_hit_passes(self):
        assert serve_run([WARM, {"request": GET_FRESH, "expect": {"hit": True}}]) == []

    def test_hit_false_fails_when_the_counter_moves(self):
        failures = serve_run([WARM, {"request": GET_FRESH, "expect": {"hit": False}}])
        assert any("a hit: daemon_html_served_html moved by 1" in f for f in failures), failures

    def test_the_hit_is_read_after_a_pre_op_that_restarts_the_counters(self):
        # protect reloads the server, which may restart its counters: the
        # hit is read around the request alone.
        steps = [WARM, {"request": GET_FRESH, "pre": [{"protect": {"variant": "deny"}}],
                        "expect": {"status_in": [401, 403], "hit": False}},
                 # The fake lifts its protection here and restarts its
                 # counters: the hit after it still shows.
                 {"request": GET_FRESH, "pre": [{"protect": {"variant": "auth-basic"}}],
                  "expect": {"hit": True}}]
        assert serve_run(steps, ["reload_resets_counters"]) == []

    def test_an_aborted_request(self):
        step = {"request": GET_FRESH, "abort_after_ms": 1, "expect": {"client_aborted": True}}
        assert serve_run([step]) == []
        failures = serve_run([step], ["answers_first"])
        assert any("an answer arrived before the client closed" in f for f in failures)

    def test_a_purge_during_the_read_is_a_miss(self):
        steps = [WARM, {"request": GET_FRESH, "pre": [
            {"purge_url": {"url": "/fresh", "form": "PURGE", "during_read": True}}],
            "expect": {"hit": False, "origin_requests_delta": 1}}]
        assert serve_run(steps) == []
        failures = serve_run(steps, ["read_ignores_purge"])
        assert any("a hit: daemon_html_served_html moved by 1" in f for f in failures), failures

    def test_a_full_read_queue_turns_the_request_away(self):
        steps = [WARM, {"request": GET_FRESH, "pre": [{"fill_read_queue": {}}], "expect": {
            "hit": False, "origin_requests_delta": 1,
            "counter_delta": {"daemon_html_read_queue_full": 1}}}]
        p = ServeFake()
        assert conf.run_row(p, serve_row(steps), BODIES, sleep=lambda s: None) == []
        # Every held request was let go and answered from the stored page.
        assert p.counters()["daemon_html_served_html"] == 4
        failures = serve_run(steps, ["queue_never_full"])
        assert any("daemon_html_read_queue_full moved by 0" in f for f in failures), failures

    @pytest.mark.parametrize("step, error", [
        ({"request": GET_FRESH, "expect": {"client_aborted": True}},
         "client_aborted needs abort_after_ms"),
        ({"request": GET_FRESH, "abort_after_ms": 1, "expect": {"client_aborted": True,
                                                                 "status": 200}},
         "expects client_aborted (true) and at most origin_requests_delta"),
        ({"request": GET_FRESH, "pre": [{"fill_read_queue": {}}, {"purge_url": {
            "url": "/fresh", "during_read": True}}], "expect": {"status": 200}},
         "holds stored-page reads twice"),
        ({"request": GET_FRESH, "process": "a", "pre": [{"fill_read_queue": {}}],
          "expect": {"status": 200}}, "a held read needs a plain step"),
        ({"request": GET_FRESH, "pre": [{"fill_read_queue": {"n": 3}}],
          "expect": {"status": 200}}, "fill_read_queue takes nothing"),
        ({"request": GET_FRESH, "pre": [{"purge_url": {"url": "/fresh", "later": True}}],
          "expect": {"status": 200}}, "purge_url names url (form, during_read)"),
    ])
    def test_validation(self, step, error):
        errors = conf.validate_row(serve_row([step]), BODIES)
        assert any(error in e for e in errors), errors


class TestStepPorts:
    def test_a_step_for_another_port_is_left_out(self):
        other = {"request": GET_FRESH, "ports": ["apache"], "expect": {"status": 599}}
        assert serve_run([WARM, other, {"request": GET_FRESH, "expect": {"hit": True}}]) == []
        ours = dict(other, ports=["nginx"])
        failures = serve_run([WARM, ours])
        assert any("status 200, expected 599" in f for f in failures), failures

    def test_ports_names_ports(self):
        step = {"request": GET_FRESH, "ports": ["lighttpd"], "expect": {"status": 200}}
        errors = conf.validate_row(serve_row([step]), BODIES)
        assert any("ports is a list of ports" in e for e in errors), errors


class TestPendingOnNginx:
    def test_the_whole_system_rows_stay_pending_everywhere(self):
        for rid in ("live-m2-differential-hit-vs-miss-proxy", "live-m2-token-binding-matrix",
                    "live-m2-race-cross-process-hit", "live-m2-unsafe-cross-process-lag"):
            row = ALL_ROWS[rid]
            assert all(conf.is_pending(row, p) for p in (*conf.PORTS, None)), rid

    def test_nginx_runs_the_rows_for_it(self):
        ids = {r["id"] for r in conf.live_rows(CASES, "nginx")}
        for rid in ("live-m2-nginx-client-abort-pending-read",
                    "live-m2-nginx-queue-full-falls-through",
                    "live-m2-breaker-trip-content", "live-m2-breaker-trip-hit-path"):
            assert rid in ids, rid
