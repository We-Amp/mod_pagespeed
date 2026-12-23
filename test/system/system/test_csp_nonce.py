#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Scripts added to pages whose Content-Security-Policy asks for a nonce.

The nonce is different in every response. The scripts that add_instrumentation
and insert_speculation_rules write must carry the one of the response they are
in, and the policy must reach the browser as it was sent, once.
"""

import re
import uuid

import pytest

from pagespeed_test_framework import PageSpeedClient, require_status_ok

FILTERS = "PageSpeedFilters=add_instrumentation,insert_speculation_rules"
FLUSH_ORIGIN = "/mod_pagespeed_test/flush_origin/csp_nonce"
PROXIED_ORIGIN = "/mod_pagespeed_test/csp_nonce_origin"
ASPNET_PAGE = "/aspnet/csp_nonce.aspx"

POLICY = re.compile(r"script-src 'nonce-([A-Za-z0-9+/=]+)'")

# What the filters add: two scripts of add_instrumentation, one of
# insert_speculation_rules.
ADDED = [
    "window.mod_pagespeed_start = Number(",
    "pagespeed.addInstrumentationInit(",
    '"prefetch"',
]
IMAGES_BEACON = "pagespeed.CriticalImages.Run("


def _check(client: PageSpeedClient, url: str, in_header: bool, added: list):
    """Loads url and checks that the scripts in added are the only ones the
    page got, and that they carry its nonce. Returns the nonce and the
    response."""
    response = client.get(url)
    require_status_ok(response, url)
    policies = response.header_values("Content-Security-Policy")
    assert len(policies) == (1 if in_header else 0), policies
    match = POLICY.search(policies[0] if in_header else response.text)
    assert match, (policies, response.text[:500])
    nonce = match.group(1)

    scripts = re.findall(r"(<script[^>]*>)(.*?)</script>", response.text, re.DOTALL)
    ours = [(tag, text) for tag, text in scripts if "own_script" not in text]
    assert len(ours) == len(added), [tag for tag, _ in ours]
    for code in added:
        assert sum(code in text for _, text in ours) == 1, (code, response.text)
    for tag, text in ours:
        assert f'nonce="{nonce}"' in tag, (nonce, tag)
        assert nonce not in text, (nonce, text)
    # These filters add no styles, and the pages have none.
    assert "<style" not in response.text, response.text
    assert set(re.findall(r'nonce="([^"]*)"', response.text)) == {nonce}
    return nonce, response


def _check_two_responses(
    client: PageSpeedClient, urls: list, in_header: bool = True, added: list = ADDED
):
    """Two requests in a row: each page has its own nonce, and nothing of the
    first one's."""
    first, _ = _check(client, urls[0], in_header, added)
    second, response = _check(client, urls[1], in_header, added)
    assert first != second
    assert first not in response.text
    assert first not in str(response.headers)


class _NonceFromApplication:
    """The application makes a nonce for each response."""

    def page_url(self, policy_in: str, name: str) -> str:
        raise NotImplementedError

    def test_same_page_twice(self, client: PageSpeedClient, policy_in: str):
        url = self.page_url(policy_in, "page") + FILTERS
        _check_two_responses(client, [url, url], policy_in == "header")


class _WithImagesBeacon(_NonceFromApplication):
    def test_with_images_beacon(self, client: PageSpeedClient, policy_in: str):
        """Two pages, as a page that has just been measured gets no beacon."""
        urls = [
            self.page_url(policy_in, uuid.uuid4().hex)
            + f"{FILTERS},prioritize_critical_images"
            for _ in range(2)
        ]
        _check_two_responses(
            client, urls, policy_in == "header", ADDED + [IMAGES_BEACON]
        )


class _ProxiedOrigin(_NonceFromApplication):
    def page_url(self, policy_in: str, name: str) -> str:
        return f"{PROXIED_ORIGIN}/{policy_in}/{name}.html?"


@pytest.mark.nginx_only
@pytest.mark.parametrize("policy_in", ["header", "meta"])
class TestNonceFromApplicationBehindNginx(_ProxiedOrigin, _WithImagesBeacon):
    pass


@pytest.mark.envoy_only
@pytest.mark.parametrize("policy_in", ["header", "meta"])
class TestNonceFromApplicationBehindEnvoy(_ProxiedOrigin):
    """Without the images beacon, which Envoy has no handler for."""


@pytest.mark.iis_only
@pytest.mark.requires_fixture("aspnet_stream")
@pytest.mark.parametrize("policy_in", ["header", "meta"])
class TestNonceFromAspNet(_WithImagesBeacon):
    def page_url(self, policy_in: str, name: str) -> str:
        return f"{ASPNET_PAGE}?via={policy_in}&page={name}&"


@pytest.mark.apache_only
@pytest.mark.requires_fixture("flush_origin")
class TestNonceFromApplicationBehindApache:
    def test_header(self, client: PageSpeedClient):
        _check_two_responses(client, [f"{FLUSH_ORIGIN}?{FILTERS}"] * 2)

    def test_meta(self, client: PageSpeedClient):
        url = f"{FLUSH_ORIGIN}?via=meta&{FILTERS}"
        _check_two_responses(client, [url, url], False)


@pytest.mark.apache_only
def test_nonce_from_cgi_script(client: PageSpeedClient):
    """httpd keeps the headers of a CGI script apart from the others until it
    sends the response."""
    url = f"/mod_pagespeed_script_alias/csp_nonce.cgi?{FILTERS}"
    _check_two_responses(client, [url, url])


@pytest.mark.nginx_only
def test_nonce_from_add_header(client: PageSpeedClient):
    url = f"/mod_pagespeed_test/csp_nonce.html?{FILTERS}"
    _check_two_responses(client, [url, url])


def _check_policy_added_later(client: PageSpeedClient):
    """The module does not see a policy that the server adds to the finished
    response: the scripts go in without a nonce, and the policy arrives as
    configured, once."""
    url = f"/mod_pagespeed_test/csp_nonce.html?{FILTERS}"
    response = client.get(url)
    require_status_ok(response, url)
    assert response.header_values("Content-Security-Policy") == [
        "script-src 'nonce-c2VydmVyIHNldHM='"
    ]
    for code in ADDED:
        assert response.text.count(code) == 1, (code, response.text)
    assert "nonce=" not in response.text, response.text


@pytest.mark.apache_only
def test_policy_from_mod_headers(client: PageSpeedClient):
    _check_policy_added_later(client)


@pytest.mark.iis_only
@pytest.mark.requires_fixture("aspnet_stream")
def test_policy_from_custom_headers(client: PageSpeedClient):
    _check_policy_added_later(client)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
