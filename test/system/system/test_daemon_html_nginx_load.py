#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx: reads of stored pages never hold up the event loop.

With every stored-page read slowed to 200 ms on its thread (the module's
test seam, a slow disk), 200 concurrent requests that read the store must
not delay a request on the same worker that never touches it: a `return
204` location sampled at about 1 kHz for the length of the load has a p99
latency of at most max(10 ms, 2 x its p99 under the same load with
DaemonHtmlCache off), and never more than three quarters of the 200 ms: a busy
machine during the load with the cache off must not raise the limit above
the delay the test looks for. No read runs on the event thread
(daemon_html_serve_reads_inline stays 0) and reads did run off it
(daemon_html_serve_reads_posted moved). The pair runs for agent requests
(scope agents, a known agent's user agent) and for the shadow sample
(scope agents, browser user agents, whose reads only the 1-in-16 sample
makes). Requests the full read queue turns away go to the origin, which is
expected under this load.

Runs on the nginx lane only, on the HTML cache conformance provider's own
servers (pagespeed_test_framework/daemon_html_provider_nginx.py).
"""

import http.client
import os
import threading
import time

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf

GPTBOT = "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)"
BROWSER = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/120.0.0.0 Safari/537.36")
CONCURRENT = 200
READ_DELAY_MS = 200
PROBE_INTERVAL_S = 0.001
FLOOR_MS = 10.0
CAP_MS = READ_DELAY_MS * 3 / 4


@pytest.fixture(scope="module")
def provider(server_config):
    if conf.lane_port(server_config.server_type) != "nginx":
        pytest.skip("the nginx lane's load check")
    provided = {n.strip() for n in os.environ.get("PAGESPEED_LANE_FIXTURES", "").split(",")}
    if "daemon_html_conformance" not in provided:
        pytest.skip("lane fixture daemon_html_conformance not provided")
    return conf.load_provider("nginx", server_config)


def _live(mode: str) -> dict:
    return {"mode": mode, "agent_optimize": True,
            "vhost": {"serve_read_delay_ms": READ_DELAY_MS, "probe_204": True},
            "origin": {"app": "adversarial", "kind": "proxy"},
            "steps": [{"request": {"method": "GET", "path": "/fresh", "headers": []},
                       "expect": {"status": 200}}]}


def _p99(samples):
    ordered = sorted(samples)
    return ordered[min(len(ordered) - 1, int(len(ordered) * 0.99))]


def _load(provider, user_agent: str):
    """The probe's latencies (ms) while CONCURRENT requests for /fresh run."""
    inst = provider.instances["a"]
    done = threading.Event()
    latencies = []
    errors = []

    def probe():
        conn = http.client.HTTPConnection("127.0.0.1", inst.ports["plain"], timeout=30)
        try:
            while not done.is_set():
                start = time.perf_counter()
                conn.request("GET", "/__probe", headers={"Host": "www.example.test"})
                r = conn.getresponse()
                r.read()
                # The next probes wait for this answer, so a long wait counts for
                # each of them too: otherwise an event loop that stands still for
                # 200 ms at a time gives one slow sample among many fast ones.
                waited = (time.perf_counter() - start) * 1000.0
                while waited > 0:
                    latencies.append(waited)
                    waited -= PROBE_INTERVAL_S * 1000.0
                if r.status != 204:
                    errors.append(f"probe status {r.status}")
                    return
                time.sleep(PROBE_INTERVAL_S)
        except OSError as e:
            errors.append(f"probe: {e!r}")
        finally:
            conn.close()

    def one():
        try:
            r = provider.request("GET", "/fresh", None, [("User-Agent", user_agent)])
            if r.status != 200:
                errors.append(f"status {r.status}")
        except OSError as e:
            errors.append(repr(e))

    prober = threading.Thread(target=probe, daemon=True)
    prober.start()
    time.sleep(0.2)  # a baseline of probes before the load starts
    clients = [threading.Thread(target=one, daemon=True) for _ in range(CONCURRENT)]
    for t in clients:
        t.start()
    for t in clients:
        t.join(120)
    done.set()
    prober.join(30)
    assert not errors, errors[:5]
    assert len(latencies) > 50, f"only {len(latencies)} probes"
    return latencies


def _pair(provider, row_id: str, user_agent: str, moved: str):
    """(p99 on, p99 off, counter deltas with the cache on)."""
    provider.setup(row_id, _live("serve-cached-html"), {})
    try:
        # The page stored once, so the reads find it.
        provider.request("GET", "/fresh", None, [("User-Agent", GPTBOT)])
        provider.settle()
        before = provider.counters()
        p99_on = _p99(_load(provider, user_agent))
        provider.settle()
        after = provider.counters()
        provider.set_mode("off")
        p99_off = _p99(_load(provider, user_agent))
        provider.settle()
    finally:
        provider.teardown()
    deltas = {name: after.get(name, 0) - before.get(name, 0)
              for name in ("daemon_html_serve_reads_inline", "daemon_html_serve_reads_posted",
                           moved)}
    return p99_on, p99_off, deltas


# Up to three pairs. A pair is two loads of 200 clients, each joined for up to
# 120 s, plus the settles.
@pytest.mark.timeout(900)
@pytest.mark.parametrize("case, user_agent, moved", [
    ("agents", GPTBOT, "daemon_html_serve_reads_posted"),
    ("shadow-sample", BROWSER, "daemon_html_shadow_sampled"),
])
def test_slow_reads_never_delay_the_event_loop(provider, case, user_agent, moved):
    # The two loads run one after the other, so a busy moment of the machine can
    # fall in the first one only. An event loop that waits for the reads is slow
    # in every pair.
    for _ in range(3):
        p99_on, p99_off, deltas = _pair(provider, f"load-{case}", user_agent, moved)
        uncapped = max(FLOOR_MS, 2 * p99_off)
        bound = min(uncapped, CAP_MS)
        noisy = f", capped from {uncapped:.2f} ms: a noisy pair" if uncapped > CAP_MS else ""
        print(f"HTML cache load ({case}): probe p99 {p99_on:.2f} ms with the cache on, "
              f"{p99_off:.2f} ms off (bound {bound:.2f} ms{noisy}); {deltas}")
        assert deltas["daemon_html_serve_reads_inline"] == 0, deltas
        assert deltas[moved] > 0, deltas
        if p99_on <= bound:
            break
    assert p99_on <= bound, f"probe p99 {p99_on:.2f} ms over {bound:.2f} ms"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
