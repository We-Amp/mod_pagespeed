#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Apache: the output filter configured twice leaves the console page alone.

A packaged pagespeed.conf adds MOD_PAGESPEED_OUTPUT_FILTER for text/html
server-wide; a site that adds the same line in its virtual host gets two
instances of the filter. The first read the response's "PageSpeed: off"
line, removed it, and declined; the second no longer saw it and rewrote the
admin console page, dropping its ETag and replacing its caching headers, so
the page was downloaded in full on every visit.

Uses the "console_etag" lane fixture: console-etag.example.com adds the
filter line again in its virtual host, with collapse_whitespace on.
"""

import os
import time

import pytest

from pagespeed_test_framework import VhostClient

HOST = "console-etag.example.com"
CONSOLE = "/pagespeed_admin/"
PAGE = "/console_etag/page.html"


def _site() -> VhostClient:
    return VhostClient(HOST, "localhost", int(os.environ["PAGESPEED_SECONDARY_PORT"]))


@pytest.mark.apache_only  # the doubled filter line is Apache configuration
@pytest.mark.requires_fixture("console_etag")
class TestApacheConsoleEtag:
    def test_console_page_keeps_its_entity_tag(self):
        response = _site().get(CONSOLE)
        assert response.status == 200, response.status
        etag = response.header("ETag")
        assert etag, f"no ETag; headers {dict(response.headers)}"
        cache_control = response.header("Cache-Control") or ""
        assert "max-age=0" not in cache_control, cache_control
        assert "no-cache" in cache_control, cache_control

    def test_matching_tag_is_not_modified(self):
        etag = _site().get(CONSOLE).header("ETag")
        assert etag
        response = _site().get(CONSOLE, headers={"If-None-Match": etag})
        assert response.status == 304, response.status
        assert response.body == b""

    def test_stale_tag_gets_the_page(self):
        response = _site().get(CONSOLE, headers={"If-None-Match": '"stale-tag"'})
        assert response.status == 200, response.status
        assert response.header("ETag")
        assert response.body

    def test_a_normal_page_is_still_rewritten(self):
        # A fresh query each time, so the rewritten copy is the one answered.
        response = _site().get(f"{PAGE}?q={time.time()}")
        assert response.status == 200, response.status
        assert "   spaced    out   " not in response.text, response.text
        assert "spaced out" in response.text, response.text


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
