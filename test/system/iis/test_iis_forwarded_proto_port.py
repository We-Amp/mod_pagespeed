#!/usr/bin/env python3
# Copyright (c) 2026 We-Amp B.V.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""IIS behind a TLS-terminating proxy that reaches it on a non-default port.

The request looks like one a proxy forwards: plain http to the site's port
(PAGESPEED_XFP_VHOSTS_PORT, not 80), "Host: <name>" without a port and
"X-Forwarded-Proto: https". With RespectXForwardedProto on, IIS takes the
scheme from the header and keeps the port the request came in on, so the
rewritten stylesheet URL names https://<name>:<port>/.

xfp-plain.example.com shows that (the control). xfp-map.example.com has the
mapping the upgrade note gives for such a site:

    pagespeed MapRewriteDomain https://<name> https://<name>:<port>
    pagespeed MapOriginDomain http://localhost:<port> https://<name>:<port>

and its rewritten stylesheet URL names https://<name>/, without the port,
and the rewritten stylesheet is served when it is requested the same way.

Both sites have PreserveUrlRelativity off, so the rewritten URL is written
out in full, and BlockingRewriteKey psatest (lane fixture xfp_vhosts, set
up by setup_iis_full.ps1).
"""

import os
import re

import pytest

from pagespeed_test_framework import PageSpeedClient

_PAGE = "/xfp/page.html"
_MAP_HOST = "xfp-map.example.com"
_PLAIN_HOST = "xfp-plain.example.com"
_STYLESHEET_HREF = re.compile(
    r'<link[^>]*href="([^"]*a\.css\.pagespeed\.cf\.[^"]*)"')


def _port() -> int:
    raw = os.environ.get("PAGESPEED_XFP_VHOSTS_PORT")
    if not raw:
        pytest.fail("lane fixture xfp_vhosts is provided but "
                    "PAGESPEED_XFP_VHOSTS_PORT is not set")
    port = int(raw)
    if port in (80, 443):
        pytest.skip(f"the sites are on port {port}, a default port; "
                    "this case needs a non-default one")
    return port


_FORWARDED_HEADERS = {
    "X-Forwarded-Proto": "https",
    "X-PSA-Blocking-Rewrite": "psatest",
}


def _client(port: int) -> PageSpeedClient:
    return PageSpeedClient(
        host=os.environ.get("PAGESPEED_HOST", "localhost"), port=port)


def _forwarded_get(port: int, host: str, path: str):
    return _client(port).get(
        path, headers={"Host": host, **_FORWARDED_HEADERS})


def _rewritten_stylesheet_url(port: int, host: str) -> str:
    # Polled: a slow worker (for example under Application Verifier) can
    # answer before the blocking rewrite finishes. A timeout fails the test.
    response = _client(port).fetch_until_contains(
        _PAGE, _STYLESHEET_HREF.pattern,
        headers={"Host": host, **_FORWARDED_HEADERS})
    assert response.status == 200, (
        f"{host}{_PAGE} on port {port}: status {response.status}, expected 200")
    match = _STYLESHEET_HREF.search(response.text)
    assert match is not None, (
        f"{host}{_PAGE} on port {port}: no rewritten stylesheet link "
        f"(rewrite_css did not run); page was:\n{response.text[:2000]}")
    return match.group(1)


@pytest.mark.iis_only
@pytest.mark.requires_fixture("xfp_vhosts")
class TestForwardedProtoOnNonDefaultPort:

    def test_without_mapping_the_port_stays(self):
        port = _port()
        url = _rewritten_stylesheet_url(port, _PLAIN_HOST)
        expected = f"https://{_PLAIN_HOST}:{port}/xfp/styles/"
        assert url.startswith(expected), (
            f"control site: rewritten stylesheet URL {url!r} should start "
            f"with {expected!r} (https from X-Forwarded-Proto, the port the "
            "request came in on kept)")

    def test_mapping_writes_the_public_address(self):
        port = _port()
        url = _rewritten_stylesheet_url(port, _MAP_HOST)
        expected = f"https://{_MAP_HOST}/xfp/styles/"
        assert url.startswith(expected), (
            f"mapped site: rewritten stylesheet URL {url!r} should start "
            f"with {expected!r} (MapRewriteDomain to the public https "
            "address)")
        assert f":{port}" not in url, (
            f"mapped site: rewritten stylesheet URL {url!r} still names "
            f"port {port}")

    def test_mapped_stylesheet_is_served(self):
        port = _port()
        url = _rewritten_stylesheet_url(port, _MAP_HOST)
        path = re.sub(r"^https?://[^/]+", "", url)
        response = _forwarded_get(port, _MAP_HOST, path)
        assert response.status == 200, (
            f"mapped site: the rewritten stylesheet {path} requested as the "
            f"proxy would forward it answered {response.status}, expected 200")
        assert "xfp-marker" in response.text and "   " not in response.text, (
            f"mapped site: {path} is not the optimized stylesheet:\n"
            f"{response.text[:500]}")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
