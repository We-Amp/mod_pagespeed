#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""In-place optimization on Apache serves and records a resource only under
the URL Apache itself read for the request.

Apache matches its <Location> and <Directory> sections and applies its access
rules on its own normalized reading of the request line; the module keys the
in-place cache on the URL it parsed from that line.  Spellings both read as
the same path are optimized in place as before.  A spelling Apache reads as a
different path from the module gets Apache's own answer for the path Apache
read, without an in-place lookup or recording under the path the module
reads.

The same holds for a request Apache answers with a local ErrorDocument after
refusing it, and for a request a rewrite sends to another file: neither is
answered from the entry kept under the URL.

Fixture (setup_apache_test.sh, debug_conf_dirs): ipro/reading/ is cacheable
for 200 seconds; ipro/reading/members/ and ipro/reading/staff/ require the
X-Reading-Pass header, and staff/ answers a refusal with the ErrorDocument
ipro/reading/refused.html; next to the open/ and members/ directories, the
files open\\site.css and members\\site.css (a backslash in their names)
hold another stylesheet.
"""

import http.client
import random
import time

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_http_status,
    assert_stat_delta,
)
from pagespeed_test_framework.stats import settled_stats

READING = "/mod_pagespeed_test/ipro/reading"
OPEN = f"{READING}/open/site.css"
MEMBERS = f"{READING}/members/site.css"
STAFF = f"{READING}/staff/site.css"
# Apache reads these spellings as the files with a backslash in their names;
# the module reads the stylesheets in open/ and members/.
OPEN_SPELLED = f"{READING}/open\\site.css"
MEMBERS_SPELLED = f"{READING}/members\\site.css"
PASS = {"X-Reading-Pass": "granted"}
# ipro/variant/: site.css, and the file a rewrite serves in its place for
# a German request (setup_apache_test.sh).
VARIANT = "/mod_pagespeed_test/ipro/variant/site.css"
VARIANT_PLAIN = b"variant-plain"
VARIANT_OTHER = b"variant-other"
VARIANT_SIZE = 41
# The same folder through ProxyPass to this server (setup_apache_test.sh).
PROXIED = "/mod_pagespeed_test/ipro/proxied/site.css"

OPEN_MARKER = b"reading-open"
OTHER_MARKER = b"reading-other"
STAFF_MARKER = b"reading-staff"
# In the ErrorDocument of the staff location.
REFUSED_MARKER = b"reading-refused"
# ipro/reading/gone/ answers a name that is not a file on disk as not found,
# with a local ErrorDocument (setup_apache_test.sh).
GONE = f"{READING}/gone/site.css"
GONE_MARKER = b"reading-gone"
NOT_FOUND_MARKER = b"reading-not-found"
# The stylesheets as Apache serves them; optimized in place they are shorter.
OPEN_SIZE = 40
OTHER_SIZE = 41

_IN_PLACE_COUNTERS = [
    "ipro_served",
    "ipro_not_in_cache",
    "ipro_not_rewritable",
    "ipro_recorder_resources",
]


def _token() -> int:
    return random.randint(1, 1000000)


def _optimize_open(client: PageSpeedClient, token: int, path: str = OPEN):
    """Polls until the open stylesheet is served optimized in place."""
    response = client.fetch_until(
        f"{path}?r={token}",
        condition=lambda r: (r.status == 200 and OPEN_MARKER in r.body
                             and len(r.body) < OPEN_SIZE),
        timeout=60.0,
    )
    assert_http_status(response, 200)
    assert OPEN_MARKER in response.body
    assert OTHER_MARKER not in response.body
    assert len(response.body) < OPEN_SIZE
    return response


def _assert_apaches_own_answer(response) -> None:
    """The spelled request gets the file Apache read, as Apache serves it."""
    assert_http_status(response, 200)
    assert response.body.startswith(b"." + OTHER_MARKER), response.body
    assert len(response.body) == OTHER_SIZE, response.body


def _assert_no_in_place_activity(snapshot, send) -> None:
    before = settled_stats(snapshot, _IN_PLACE_COUNTERS)
    send()
    after = settled_stats(snapshot, _IN_PLACE_COUNTERS)
    for name in _IN_PLACE_COUNTERS:
        assert_stat_delta(before, after, name, 0)


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.requires_stats
@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("debug_conf_dirs")
class TestIproRequestReading:

    def test_access_rule_applies(self, secondary_client: PageSpeedClient):
        """The members stylesheet is answered only with the header."""
        token = _token()
        assert_http_status(secondary_client.get(f"{MEMBERS}?r={token}"), 403)
        assert_http_status(
            secondary_client.get(f"{MEMBERS}?r={token}", headers=PASS), 200)

    def test_spellings_read_alike_are_optimized_in_place(
        self, secondary_client: PageSpeedClient
    ):
        """The plain path, an escaped letter and a doubled slash name the same
        file to Apache and to the module, and are the module's own spelling
        of the path; each is optimized in place."""
        for path in (
            OPEN,
            f"{READING}/open/%73ite.css",
            f"{READING}/open//site.css",
        ):
            _optimize_open(secondary_client, _token(), path)

    def test_non_canonical_spellings_are_left_to_apache(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """A dot segment, an escaped dot segment and a single-dot segment name
        the open stylesheet to Apache and to the module, but are not the
        module's own spelling of the path.  Each gets Apache's own answer,
        without an in-place lookup or recording, before and after the plain
        path is optimized in place."""
        token = _token()
        spellings = (
            f"{READING}/x/../open/site.css",
            f"{READING}/x/%2e%2e/open/site.css",
            f"{READING}/open/./site.css",
        )

        def send():
            for _ in range(3):
                for path in spellings:
                    response = secondary_client.get(f"{path}?r={token}")
                    assert_http_status(response, 200, path)
                    assert response.body.startswith(b"." + OPEN_MARKER), path
                    assert len(response.body) == OPEN_SIZE, path

        _assert_no_in_place_activity(secondary_stats_snapshot, send)
        _optimize_open(secondary_client, token)
        _assert_no_in_place_activity(secondary_stats_snapshot, send)

    def test_spelling_read_differently_is_not_served_another_entry(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """Once the open stylesheet is optimized in place, a spelling Apache
        reads as another file gets that file, unoptimized, without an in-place
        lookup."""
        token = _token()
        _optimize_open(secondary_client, token)
        _assert_no_in_place_activity(
            secondary_stats_snapshot,
            lambda: _assert_apaches_own_answer(
                secondary_client.get(f"{OPEN_SPELLED}?r={token}")))

    def test_spelling_read_differently_records_nothing(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """A spelling Apache reads as another file is neither looked up nor
        recorded: the open stylesheet, asked for afterwards under the same
        query, is optimized from its own content."""
        token = _token()

        def send():
            for _ in range(3):
                _assert_apaches_own_answer(
                    secondary_client.get(f"{OPEN_SPELLED}?r={token}"))

        _assert_no_in_place_activity(secondary_stats_snapshot, send)
        _optimize_open(secondary_client, token)

    def test_fragment_in_the_query_is_left_to_apache(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """A fragment after the query is dropped from the module's URL but
        stays on the request line.  Apache refuses such a request itself; it
        is neither looked up nor recorded, before or after the plain path is
        optimized in place."""
        token = _token()

        def send():
            for _ in range(3):
                response = secondary_client.get(f"{OPEN}?r={token}#f")
                assert_http_status(response, 400)

        _assert_no_in_place_activity(secondary_stats_snapshot, send)
        _optimize_open(secondary_client, token)
        _assert_no_in_place_activity(secondary_stats_snapshot, send)

    @pytest.mark.parametrize("headers", [
        # A per-directory rule to a local file (an internal redirect).
        {"Accept-Language": "de"},
        # A server-context rule to a local file (no redirect, same URI).
        {"X-Variant": "server"},
        # A per-directory [P] rule to another server (no redirect, same URI).
        {"X-Variant": "proxy"},
    ], ids=["per-directory", "server-context", "per-directory-proxy"])
    def test_file_a_rewrite_chose_for_one_client_is_not_recorded(
        self, secondary_client: PageSpeedClient, headers
    ):
        """A rewrite picks another file, or another server, for a request
        that carries a header, and the response carries no Vary.  That
        response is not recorded under the URL: a client without the header
        still gets the URL's own file, which is optimized in place."""
        token = _token()
        url = f"{VARIANT}?r={token}"
        for _ in range(10):
            response = secondary_client.get(url, headers=headers)
            assert_http_status(response, 200)
            assert VARIANT_OTHER in response.body, response.body
            time.sleep(0.3)
        response = secondary_client.get(url)
        assert_http_status(response, 200)
        assert VARIANT_PLAIN in response.body, response.body
        response = secondary_client.fetch_until(
            url,
            condition=lambda r: (r.status == 200 and VARIANT_PLAIN in r.body
                                 and len(r.body) < VARIANT_SIZE),
            timeout=60.0,
        )
        assert_http_status(response, 200)
        assert VARIANT_PLAIN in response.body, response.body

    @pytest.mark.parametrize("headers", [
        {"Accept-Language": "de"},
        {"X-Variant": "server"},
        {"X-Variant": "proxy"},
    ], ids=["per-directory", "server-context", "per-directory-proxy"])
    def test_file_a_rewrite_chose_is_not_served_the_urls_entry(
        self, secondary_client: PageSpeedClient, headers
    ):
        """Once the URL's own file is optimized in place, a request a rewrite
        sends to another file or server still gets that other file, not the
        entry kept under the URL."""
        url = f"{VARIANT}?r={_token()}"
        secondary_client.fetch_until(
            url,
            condition=lambda r: (r.status == 200 and VARIANT_PLAIN in r.body
                                 and len(r.body) < VARIANT_SIZE),
            timeout=60.0,
        )
        response = secondary_client.get(url, headers=headers)
        assert_http_status(response, 200)
        assert VARIANT_OTHER in response.body, response.body
        assert VARIANT_PLAIN not in response.body, response.body

    def test_refusal_with_an_error_document_stays_a_refusal(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """Once the staff stylesheet is served in place to a client holding
        the pass, a client without it still gets the 403 and the location's
        ErrorDocument, without an in-place lookup under the stylesheet's
        URL."""
        url = f"{STAFF}?r={_token()}"

        def refused():
            response = secondary_client.get(url)
            assert_http_status(response, 403)
            assert REFUSED_MARKER in response.body, response.body
            assert STAFF_MARKER not in response.body, response.body

        refused()
        served = secondary_stats_snapshot().get("ipro_served", 0)
        secondary_client.fetch_until(
            url,
            condition=lambda r: (
                r.status == 200 and STAFF_MARKER in r.body
                and secondary_stats_snapshot().get("ipro_served", 0) > served),
            timeout=60.0,
            headers=PASS,
        )
        _assert_no_in_place_activity(secondary_stats_snapshot, refused)

    def test_resource_name_the_site_answers_as_not_found_gets_its_error_page(
        self, secondary_client: PageSpeedClient
    ):
        """Where the site answers names of files that are not on disk as not
        found, with a local ErrorDocument, an optimized-resource name there
        gets that error page.  The same name next to a stylesheet the site
        does not gate is answered with the stylesheet."""
        response = secondary_client.get(GONE)
        assert_http_status(response, 200)
        assert GONE_MARKER in response.body, response.body

        response = secondary_client.get(f"{GONE}.pagespeed.ce.0.css")
        assert_http_status(response, 404)
        assert NOT_FOUND_MARKER in response.body, response.body
        assert GONE_MARKER not in response.body, response.body

        response = secondary_client.get(f"{OPEN}.pagespeed.ce.0.css")
        assert_http_status(response, 200)
        assert OPEN_MARKER in response.body, response.body

    def test_proxied_resource_with_a_query_is_optimized_in_place(
        self, secondary_client: PageSpeedClient
    ):
        """A stylesheet answered through ProxyPass, asked for with a query,
        is still recorded and optimized in place."""
        token = _token()
        url = f"{PROXIED}?r={token}"
        response = secondary_client.get(url)
        assert_http_status(response, 200)
        assert VARIANT_PLAIN in response.body, response.body
        response = secondary_client.fetch_until(
            url,
            condition=lambda r: (r.status == 200 and VARIANT_PLAIN in r.body
                                 and len(r.body) < VARIANT_SIZE),
            timeout=60.0,
        )
        assert_http_status(response, 200)
        assert VARIANT_PLAIN in response.body, response.body

    def test_request_line_naming_another_scheme_is_left_to_apache(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """A request line naming https on the plain-http port is routed by
        Apache on its own scheme and the Host header; it gets Apache's answer
        without an in-place lookup or recording under the https URL."""
        token = _token()
        target = (f"https://{secondary_client.host}:{secondary_client.port}"
                  f"{OPEN}?r={token}")

        def send():
            for _ in range(3):
                conn = http.client.HTTPConnection(
                    secondary_client.proxy_host, secondary_client.proxy_port,
                    timeout=30)
                try:
                    conn.putrequest("GET", target, skip_host=True,
                                    skip_accept_encoding=True)
                    conn.putheader(
                        "Host",
                        f"{secondary_client.host}:{secondary_client.port}")
                    conn.endheaders()
                    response = conn.getresponse()
                    body = response.read()
                finally:
                    conn.close()
                assert response.status == 200, (response.status, body)
                assert body.startswith(b"." + OPEN_MARKER), body
                assert len(body) == OPEN_SIZE, body

        _assert_no_in_place_activity(secondary_stats_snapshot, send)

    def test_spelling_beside_an_access_rule_is_left_to_apache(
        self, secondary_client: PageSpeedClient, secondary_stats_snapshot
    ):
        """With the members stylesheet recorded, a spelling Apache reads as a
        file outside the members location gets that file, without an
        in-place lookup under the members path."""
        token = _token()
        assert_http_status(
            secondary_client.get(f"{MEMBERS}?r={token}", headers=PASS), 200)
        _assert_no_in_place_activity(
            secondary_stats_snapshot,
            lambda: _assert_apaches_own_answer(
                secondary_client.get(f"{MEMBERS_SPELLED}?r={token}")))


@pytest.mark.apache_only
@pytest.mark.requires_module
class TestIproHostHeaderReading:
    """A request whose Host header spells the host differently is neither
    served from nor stored into the in-place entry of the name httpd serves
    the request under."""

    # ipro/cc200/example.css as Apache serves it; shorter once optimized.
    ORIGINAL_SIZE = 41

    def test_host_header_spelled_differently_is_left_to_apache(
        self, client: PageSpeedClient, test_root: str
    ):
        path = f"{test_root}/ipro/cc200/example.css?r={_token()}"
        plain = {"Host": f"ipro-host.example.com:{client.port}"}
        spelled = (
            {"Host": f"ipro-host.example.com.:{client.port}"},
            {"Host": f"IPRO-host.example.com:{client.port}"},
        )

        # Nothing is stored under the plain name by the spelled requests: the
        # first request with the plain name still gets the original.
        for _ in range(3):
            for headers in spelled:
                response = client.get(path, headers=headers)
                assert_http_status(response, 200)
                assert len(response.body) == self.ORIGINAL_SIZE, headers
            time.sleep(0.5)
        response = client.get(path, headers=plain)
        assert_http_status(response, 200)
        assert len(response.body) == self.ORIGINAL_SIZE

        # Once the plain name's entry is optimized, the spelled requests do
        # not get it.
        response = client.fetch_until(
            path,
            condition=lambda r: len(r.body) < self.ORIGINAL_SIZE,
            timeout=60.0,
            headers=plain,
        )
        assert_http_status(response, 200)
        for headers in spelled:
            response = client.get(path, headers=headers)
            assert_http_status(response, 200)
            assert len(response.body) == self.ORIGINAL_SIZE, headers


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
