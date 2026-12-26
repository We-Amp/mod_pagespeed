#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The HTML cache and the script that measures critical CSS.

Runs on the HTML cache conformance provider's own servers, on a lane that
provides the daemon_html_conformance fixture. Not part of
test_daemon_html_conformance.py: that file holds only the rows of the
conformance table, which its shards divide among themselves.
"""

import os
import time
import urllib.parse

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework.client import _read_fetch_until_retries, _read_timeout_multiplier
from pagespeed_test_framework.stats import extract_beacon_params

CASES = conf.load_cases()
# As for a row of the conformance table: the provider's own waits report
# their errors before pytest-timeout stops the test.
ROW_TIMEOUT_S = max(300, int(120 * _read_timeout_multiplier() * (1 + _read_fetch_until_retries())))


@pytest.fixture(scope="module")
def provider(server_config):
    provided = {n.strip() for n in os.environ.get("PAGESPEED_LANE_FIXTURES", "").split(",")}
    if "daemon_html_conformance" not in provided:
        pytest.skip("lane fixture daemon_html_conformance not provided")
    port = conf.lane_port(server_config.server_type)
    p = conf.load_provider(port, server_config) if port is not None else None
    if p is None:
        pytest.skip(f"no HTML cache conformance provider for the {server_config.server_type} lane")
    yield p
    p.close()


# A page with CSS to measure, and a browser that opens it.
MEASURED_PAGE = {
    "mode": "serve-cached-html",
    "agent_optimize": True,
    "vhost": {"serve_scope": "all", "filters": ["prioritize_critical_css"]},
    "origin": {
        "status": 200,
        "headers": [["Content-Type", "text/html; charset=utf-8"], ["Cache-Control", "max-age=300"]],
        "body_ref": "measured",
    },
}
MEASURED_BODY = (
    "<!doctype html><html><head><title>Measured page</title>"
    '<link rel="stylesheet" href="/measured.css"></head>'
    '<body><p class="used">Some text</p></body></html>'
)
BROWSER = [
    ("User-Agent", "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                   "(KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36"),
    ("Sec-Fetch-Dest", "document"),
]


@pytest.mark.timeout(ROW_TIMEOUT_S)
def test_a_stored_page_does_not_hold_the_measuring_script(provider):
    """The HTML cache stores a page as the origin sent it, so a visitor never
    gets the measuring script, with its one-time number, of someone else.

    Every page here comes from the HTML cache, except the first. No number
    shows twice, and the reports for numbers that came with a stored page are
    accepted: after three of them the page is asked once a minute. While
    reports are refused it is asked again after 5 seconds.
    """
    provider.setup("measuring-script", MEASURED_PAGE, dict(CASES["bodies"], measured=MEASURED_BODY))
    try:
        provider.origin.files["/measured.css"] = (
            "text/css", b".used { color: red; } .unused { color: blue; }")

        def view():
            response = provider.request("GET", "/page", None, BROWSER)
            assert response.status == 200
            text = response.body.decode("utf-8")
            assert "Measured page" in text
            return extract_beacon_params(text)

        view()
        provider.settle()
        assert provider.stored_entry("/page", None) is not None
        served_before = provider.counters().get(conf.SERVED_HTML_COUNTER, 0)
        origin_before = len(provider.origin_requests())

        nonces, views = [], 0
        deadline = time.monotonic() + 60
        while len(nonces) < 3:
            assert time.monotonic() < deadline, f"{len(nonces)} of {views} views were asked"
            params = view()
            views += 1
            if params is None:
                time.sleep(0.5)
                continue
            assert params["nonce"] not in nonces, nonces
            nonces.append(params["nonce"])
            url = urllib.parse.quote(urllib.parse.unquote(params["url"]), safe="")
            answer = provider.request(
                "GET",
                f"{params['path']}?url={url}&oh={params['hash']}&n={params['nonce']}&cs=.used",
                None,
                BROWSER,
            )
            assert answer.status == 204, answer
        quiet_until = time.monotonic() + 10
        while time.monotonic() < quiet_until:
            assert view() is None, "asked again: the reports were not accepted"
            views += 1
            time.sleep(0.5)

        provider.settle()
        served = provider.counters().get(conf.SERVED_HTML_COUNTER, 0) - served_before
        assert served == views
        assert len(provider.origin_requests()) == origin_before
    finally:
        provider.teardown()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
