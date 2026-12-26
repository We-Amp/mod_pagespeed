# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""agent_optimize negotiation / cloaking-safety parity.

mod_pagespeed 1.1 has NO markdown render moat (no headless browser). Whatever the
agent_optimize configuration, an ``Accept: text/markdown`` request for an HTML
page MUST receive a normal HTML 200 — never a markdown body and never a 4xx
decline. That "never mis-serve, never cloak" invariant is the load-bearing
safety property, and because this file runs under EVERY port's system-test job
(Apache / nginx / Envoy / IIS), a pass on all of them IS the port-parity proof.

With ``AgentOptimize on`` (the operator flag is the only gate, with no
server-side entitlement of any kind) an ``Accept: text/markdown`` HTML response
also names ``Accept`` in ``Vary``. Two servers of the secondary port that
differ in that option alone show it (lane fixture secondary_vhosts).

Ported intent: port-parity for negotiation and safety; the render-fidelity
rows do not apply on 1.1, which has no headless browser.
"""

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_http_status,
)

# A plain HTML page present in the example site on every port.
_HTML_PAGE = "extend_cache.html"


class TestAgentNegotiationSafety:
    """Invariants that hold on the DEFAULT server config (agent_optimize off).

    These need no special configuration, so they run — and must
    pass identically — on every port.
    """

    def test_markdown_accept_serves_html_not_markdown(
        self, client: PageSpeedClient, example_root: str
    ):
        # 1.1 never renders markdown: an Accept: text/markdown request for an
        # HTML page gets a normal HTML 200, never a markdown body.
        response = client.get(
            f"{example_root}/{_HTML_PAGE}",
            headers={"Accept": "text/markdown"},
        )
        assert_http_status(response, 200)
        content_type = response.header("Content-Type").lower()
        assert "markdown" not in content_type, (
            f"1.1 must never serve markdown; got Content-Type: {content_type!r}"
        )

    def test_markdown_accept_does_not_decline(
        self, client: PageSpeedClient, example_root: str
    ):
        # The agent request must never be turned into a 4xx (e.g. 406).
        response = client.get(
            f"{example_root}/{_HTML_PAGE}",
            headers={"Accept": "text/markdown"},
        )
        assert_http_status(response, 200)

    def test_wildcard_accept_serves_html(
        self, client: PageSpeedClient, example_root: str
    ):
        # A wildcard accept must behave exactly like a normal browser request
        # (it never opts into markdown).
        response = client.get(
            f"{example_root}/{_HTML_PAGE}",
            headers={"Accept": "*/*"},
        )
        assert_http_status(response, 200)
        content_type = response.header("Content-Type").lower()
        assert "markdown" not in content_type


@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("secondary_vhosts")
class TestAgentNegotiationOption:
    """What ``AgentOptimize on`` changes: ``Vary: Accept``, nothing else.

    Neither server rewrites images, which would name Accept as well.
    """

    @staticmethod
    def _get(vhost_client, option: str, accept: str):
        response = vhost_client(f"agent-optimize-{option}.example.com").get(
            f"/mod_pagespeed_example/{_HTML_PAGE}", headers={"Accept": accept}
        )
        assert_http_status(response, 200)
        assert response.header("Content-Type").lower().startswith("text/html")
        # The module handled the page: only then does its Vary say anything.
        assert response.header("X-Mod-Pagespeed") or response.header("X-Page-Speed")
        names = [
            name.strip().lower()
            for key, value in response.raw_headers
            if key.lower() == "vary"
            for name in value.split(",")
        ]
        return names, response.text

    def test_markdown_request_varies_on_accept_with_the_option(self, vhost_client):
        names_on, body_on = self._get(vhost_client, "on", "text/markdown")
        names_off, body_off = self._get(vhost_client, "off", "text/markdown")
        # Whole names: Accept-Encoding is not Accept.
        assert names_on.count("accept") == 1, names_on
        assert "accept" not in names_off, names_off
        assert body_on == body_off

    @pytest.mark.parametrize("accept", ["text/html", "*/*"])
    def test_browser_request_is_the_same_with_the_option(self, vhost_client, accept):
        names_on, body_on = self._get(vhost_client, "on", accept)
        names_off, body_off = self._get(vhost_client, "off", accept)
        assert "accept" not in names_on, names_on
        assert (names_on, body_on) == (names_off, body_off)


if __name__ == "__main__":
    # Route through SystemExit: a bare pytest.main(...) only returns its
    # status, and a test main that drops it exits 0 on a red suite --
    # vacuously green, the gate cannot report failure.
    raise SystemExit(pytest.main([__file__, "-v"]))
