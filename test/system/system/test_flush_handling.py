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

"""Flush events in the middle of an HTTP response.

Ported from: pagespeed/system/system_tests/flush_handling.sh and
pagespeed/system/system_tests/image_rewrite_with_flush.sh

The chunked, slow-flushing test origin
(test/system/pagespeed_test_framework/flush_origin.py, reverse-proxied at
/mod_pagespeed_test/flush_origin/ with flushpackets=on) reproduces the PHP
pages of the bash suite: it sets a response header and, for the "with
flush" routes, flushes mid-body. The header must survive the flush exactly
once, and image rewriting must still reach elements on both sides of the
flush.
"""

import http.client
import socket
import uuid

import pytest

from pagespeed_test_framework import fetch_chunks, require_status_ok

ROUTE = "/mod_pagespeed_test/flush_origin"


@pytest.mark.requires_fixture("flush_origin")
class TestFlushHandlingHeaders:
    """Bash: Headers are not destroyed by a flush event (flush_handling.sh)."""

    @pytest.mark.parametrize("route, header_value", [
        pytest.param("withoutflush", "without_flush", id="without-flush"),
        pytest.param("withflush", "with_flush", id="with-flush"),
    ])
    def test_headers_are_not_destroyed_by_a_flush_event(
        self, client, route, header_value
    ):
        response = client.get(f"{ROUTE}/{route}")
        require_status_ok(response, route)
        pagespeed_headers = (
            response.header_values("X-Mod-Pagespeed")
            + response.header_values("X-Page-Speed")
        )
        assert len(pagespeed_headers) == 1, (
            f"{route}: expected exactly one PageSpeed header, got {pagespeed_headers}"
        )
        assert response.header_values("X-My-PHP-Header") == [header_value], (
            f"{route}: X-My-PHP-Header "
            f"{response.header_values('X-My-PHP-Header')}, expected [{header_value!r}]"
        )


@pytest.mark.requires_fixture("flush_origin")
class TestOriginHeadersWithoutBodyBytes:
    """The output filter reaches the end of the response without having seen a
    body byte (a HEAD request, a 200 with an empty body): the origin's headers
    must still be written back, not replaced by an empty set."""

    @pytest.mark.parametrize("method", [
        pytest.param("get", id="empty-body-200"),
        pytest.param("head", id="head"),
    ])
    def test_origin_headers_survive(self, client, method):
        response = getattr(client, method)(f"{ROUTE}/empty_html")
        require_status_ok(response, f"{method} empty_html")
        if method == "get":
            assert response.body == b"", response.body
        assert response.header_values("Link") == [
            "</mod_pagespeed_test/empty_html.css>; rel=preload; as=style"
        ], response.raw_headers
        assert any(
            "origin_cookie=1" in v for v in response.header_values("Set-Cookie")
        ), response.raw_headers
        # The module replaces Cache-Control on HTML by default; the directives
        # it does not touch (must-revalidate) and the origin's private, which
        # it keeps, are what shows the origin's header was read back rather
        # than dropped.
        assert response.header_values("Cache-Control") == [
            "max-age=0, no-cache, must-revalidate, private"
        ], response.raw_headers
        assert len(response.header_values("X-Mod-Pagespeed")) == 1, response.raw_headers


@pytest.mark.apache_only  # the flush path that sends the headers early
@pytest.mark.requires_fixture("flush_origin")
class TestPolicyIsReadAfterAnEarlyFlush:
    """A page whose doctype is flushed before its first element is
    rewritten under its Content-Security-Policy.

    doctype_flush flushes its doctype before <html>.  Under script-src 'self'
    outline_javascript leaves its inline script where it is.
    """

    def _get(self, server_config, client, query):
        """The Content-Security-Policy values and the body of doctype_flush
        with outline_javascript requested, the origin's second window held
        until the flushed headers have reached this client."""
        gate = uuid.uuid4().hex
        conn = http.client.HTTPConnection(
            server_config.host, server_config.port, timeout=30
        )
        try:
            conn.request(
                "GET",
                f"{ROUTE}/doctype_flush"
                f"?PageSpeedFilters=%2Boutline_javascript&gate={gate}{query}",
            )
            response = conn.getresponse()
            assert response.status == 200, response.status
            release = client.get(f"{ROUTE}/release?key={gate}")
            require_status_ok(release, "flush_origin/release")
            body = response.read().decode("utf-8")
            policies = response.headers.get_all("Content-Security-Policy") or []
        finally:
            conn.close()
        return policies, body

    def test_a_script_is_outlined_when_there_is_no_policy(self, server_config, client):
        """The control: the filter is on and the script is large enough."""
        policies, body = self._get(server_config, client, "&csp=none")
        assert policies == [], policies
        assert ".pagespeed.jo." in body, body[:500]
        assert "<script>window.doctype_flush=" not in body, body[:500]

    def test_a_script_the_policy_blocks_stays_inline(self, server_config, client):
        policies, body = self._get(server_config, client, "")
        assert policies == ["script-src 'self'"], policies
        assert "<script>window.doctype_flush=" in body, body[:500]
        assert ".pagespeed.jo." not in body, body[:500]


@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("flush_origin", "secondary_vhosts")
class TestImageRewriteWithFlush:
    """Bash: Image rewrite with flush (image_rewrite_with_flush.sh)."""

    def test_image_rewrite_with_flush(self, vhost_client):
        """Bash: fetch_until -save $URL 'fgrep -c .pagespeed.ic' 2."""
        vhost_client("image-rewrite-with-flush.example.com").fetch_until_count(
            f"{ROUTE}/image_rewrite_with_flush", r"\.pagespeed\.ic", 2,
        )


@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("flush_origin", "secondary_vhosts")
class TestFollowFlushes:
    """Bash: Follow flushes does what it should do (follow_flushes.sh).

    check_flushing flush 2.2 5: through flush.example.com every chunk
    arrives within 2.2 s of the previous read and at least five chunks
    arrive. The flushing origin stands in for the PHP page.
    """

    def test_follow_flushes_streams_timely_chunks(self, vhost_client, server_config):
        precheck = vhost_client("flush.example.com").get(f"{ROUTE}/withoutflush")
        require_status_ok(precheck, "flush.example.com withoutflush")
        try:
            response = fetch_chunks(
                server_config.secondary_host,
                server_config.secondary_port,
                f"http://flush.example.com{ROUTE}/slow_flushing_html_response",
                "flush.example.com",
                timeout=2.2,
            )
        except socket.timeout as err:
            pytest.fail(f"a chunk took longer than 2.2 s ({err}): flushes were not followed")
        assert response.status == 200 and response.chunked, (
            f"status {response.status}, chunked={response.chunked}"
        )
        assert len(response.chunks) >= 5, (
            f"expected at least 5 chunks, got {len(response.chunks)}: "
            f"{[c.data[:40] for c in response.chunks]}"
        )


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
