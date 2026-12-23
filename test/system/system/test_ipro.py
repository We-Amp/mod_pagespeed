#!/usr/bin/env python3
# Copyright 2024 Google LLC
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

"""In-Place Resource Optimization (IPRO) tests.

Ported from: pagespeed/system/system_tests/ipro_caching.sh

These tests verify that IPRO flow uses the cache correctly.
"""

import os
import random
import re
import secrets
import socket
import subprocess
import time
from typing import Dict

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_http_status,
    assert_stat_delta,
    assert_stat_increased,
    assert_file_size,
    require_status_ok,
)
from pagespeed_test_framework.stats import (
    extract_headers,
    scrape_header,
    settled_stats,
)


# Every counter the IPRO caching tests assert an exact first-request delta on.
_IPRO_FIRST_REQUEST_COUNTERS = [
    "cache_hits",
    "cache_misses",
    "ipro_served",
    "ipro_not_rewritable",
    "ipro_not_in_cache",
    "ipro_recorder_resources",
    "ipro_recorder_inserted_into_cache",
    "ipro_recorder_not_cacheable",
    "image_rewrites",
]


def _wait_for_stat_delta(snapshot, before, name, expected=1, timeout=15.0):
    """Poll `snapshot` until `name` has moved by `expected` since `before`.

    On nginx the recorder's final cache write runs on a background thread
    after the response has gone out, so its counters land shortly after the
    first request returns instead of before. Returns the snapshot that
    showed the delta; fails the test if it never does.
    """
    deadline = time.monotonic() + timeout
    while True:
        current = snapshot()
        delta = current.get(name, 0) - before.get(name, 0)
        if delta == expected:
            return current
        if time.monotonic() >= deadline:
            pytest.fail(
                f"{name} delta should be {expected} within {timeout}s, "
                f"got {delta}")
        time.sleep(0.2)


class TestIproCaching:
    """Tests for IPRO caching behavior.

    Bash original:
        start_test IPRO flow uses cache as expected.
        IPRO_HOST=http://ipro.example.com
        IPRO_ROOT=$IPRO_HOST/mod_pagespeed_test/ipro
        URL=$IPRO_ROOT/test_image_dont_reuse2.png
    """

    @pytest.mark.requires_stats
    @pytest.mark.requires_secondary
    def test_ipro_caching_flow(
        self,
        secondary_client: PageSpeedClient,
        secondary_stats_snapshot,
    ):
        """IPRO flow should use cache as expected.

        First request: resource not in cache, runs recorder flow
        Second request: resource found in cache, served optimized
        """
        ipro_root = "/mod_pagespeed_test/ipro"
        url = f"{ipro_root}/test_image_dont_reuse2.png"

        # Read stats from secondary vhost (same vhost that handles IPRO requests)
        stats_0 = settled_stats(secondary_stats_snapshot, _IPRO_FIRST_REQUEST_COUNTERS)

        # First IPRO request
        response_1 = secondary_client.get(url)
        assert_http_status(response_1, 200)
        stats_1 = secondary_stats_snapshot()

        # Resource not in cache the first time
        assert_stat_delta(stats_0, stats_1, "cache_hits", 0)
        assert_stat_delta(stats_0, stats_1, "cache_misses", 1)
        assert_stat_delta(stats_0, stats_1, "ipro_served", 0)
        assert_stat_delta(stats_0, stats_1, "ipro_not_rewritable", 0)

        # Runs ipro recorder flow and inserts into cache
        assert_stat_delta(stats_0, stats_1, "ipro_not_in_cache", 1)
        assert_stat_delta(stats_0, stats_1, "ipro_recorder_resources", 1)
        stats_1 = _wait_for_stat_delta(
            secondary_stats_snapshot, stats_0,
            "ipro_recorder_inserted_into_cache")

        # Image doesn't get rewritten the first time
        assert_stat_delta(stats_0, stats_1, "image_rewrites", 0)

        # Second IPRO request - wait for optimization
        # Original file is 15131 bytes, optimized is ~11395
        response_2 = secondary_client.fetch_until(
            url,
            condition=lambda r: len(r.body) < 12000,
            timeout=30.0,
        )
        assert_http_status(response_2, 200)
        stats_2 = secondary_stats_snapshot()

        # Resource found in cache
        assert_stat_increased(stats_1, stats_2, "cache_hits", min_increase=1)
        assert_stat_increased(stats_1, stats_2, "ipro_served", min_increase=1)
        assert_stat_delta(stats_1, stats_2, "ipro_not_rewritable", 0)

        # fetch_until polling may arrive before the recorder's async cache
        # insert is visible, triggering one additional cache miss and recorder
        # run. Allow 0-1 for these inherently racy stats.
        for stat_name in ("ipro_not_in_cache", "ipro_recorder_resources"):
            delta = (stats_2.get(stat_name, 0) - stats_1.get(stat_name, 0))
            assert 0 <= delta <= 1, (
                f"{stat_name} delta should be 0 or 1, got {delta}")

        # Image gets rewritten (allow 1-2 due to advisory locks)
        assert_stat_increased(stats_1, stats_2, "image_rewrites", min_increase=1)

    @pytest.mark.requires_stats
    @pytest.mark.requires_secondary
    def test_ipro_uncacheable_not_re_recorded(
        self,
        secondary_client: PageSpeedClient,
        secondary_stats_snapshot,
    ):
        """IPRO should not re-record uncacheable resources.

        Bash original:
            start_test "IPRO flow doesn't copy uncacheable resources multiple times."
            URL=$IPRO_ROOT/nocache/test_image_dont_reuse.png
        """
        ipro_root = "/mod_pagespeed_test/ipro"
        url = f"{ipro_root}/nocache/test_image_dont_reuse.png"

        # Read stats from secondary vhost (same vhost that handles IPRO requests)
        stats_0 = settled_stats(secondary_stats_snapshot, _IPRO_FIRST_REQUEST_COUNTERS)

        # First request - resource not cacheable
        response_1 = secondary_client.get(url)
        assert_http_status(response_1, 200)
        stats_1 = secondary_stats_snapshot()

        # Resource not in cache
        assert_stat_delta(stats_0, stats_1, "cache_hits", 0)
        assert_stat_delta(stats_0, stats_1, "cache_misses", 1)
        assert_stat_delta(stats_0, stats_1, "ipro_served", 0)

        # Runs recorder but resource is not cacheable
        assert_stat_delta(stats_0, stats_1, "ipro_not_in_cache", 1)
        assert_stat_delta(stats_0, stats_1, "ipro_recorder_resources", 1)
        stats_1 = _wait_for_stat_delta(
            secondary_stats_snapshot, stats_0, "ipro_recorder_not_cacheable")

        # Uncacheable, so no rewrites
        assert_stat_delta(stats_0, stats_1, "image_rewrites", 0)

        # The recorder writes the "not rewritable" failure entry to the HTTP
        # cache via RememberFailure().  For the in-memory LRU cache this is
        # synchronous, but give a small window for the output-filter chain to
        # finish in case of scheduling jitter.
        time.sleep(1)

        # Second request — the failure entry should now be in cache, so the
        # server returns "not rewritable" without running the recorder again.
        # If the cache write from the first request hasn't landed yet (rare),
        # retry a few times with a pause rather than firing many requests in
        # a tight loop (which would launch extra recorders and perturb stats).
        for attempt in range(5):
            stats_before_2 = secondary_stats_snapshot()
            response_2 = secondary_client.get(url)
            assert_http_status(response_2, 200)
            stats_2 = secondary_stats_snapshot()
            nr_delta = (stats_2.get("ipro_not_rewritable", 0) -
                        stats_before_2.get("ipro_not_rewritable", 0))
            if nr_delta == 1:
                break
            # Failure entry not visible yet — sleep and retry.
            time.sleep(2)
        else:
            pytest.fail(
                "ipro_not_rewritable did not increment by 1 on the second "
                f"request after 5 attempts (last delta: {nr_delta})")

        # The second request should not have run the recorder.
        assert_stat_delta(stats_before_2, stats_2, "ipro_recorder_resources", 0)

        # Third request — same as second: cached failure entry, no recorder.
        # Use the same retry loop as the second request: the short-lived
        # RecentFetchFailed cache entry may have been evicted or may not be
        # visible yet after the second request's cache write, so we retry.
        for attempt in range(5):
            stats_before_3 = secondary_stats_snapshot()
            response_3 = secondary_client.get(url)
            assert_http_status(response_3, 200)
            stats_3 = secondary_stats_snapshot()
            nr_delta_3 = (stats_3.get("ipro_not_rewritable", 0) -
                          stats_before_3.get("ipro_not_rewritable", 0))
            if nr_delta_3 == 1:
                break
            time.sleep(2)
        else:
            pytest.fail(
                "ipro_not_rewritable did not increment by 1 on the third "
                f"request after 5 attempts (last delta: {nr_delta_3})")

        # The third request should not have run the recorder.
        assert_stat_delta(stats_before_3, stats_3, "ipro_recorder_resources", 0)


class TestIproImplicitCacheTtl:
    """Tests that IPRO respects ImplicitCacheTtlMs.

    Bash original:
        start_test "IPRO respects ImplicitCacheTtlMs."
    """

    @pytest.mark.requires_secondary
    @pytest.mark.slow
    def test_ipro_implicit_cache_ttl(self, secondary_client: PageSpeedClient):
        """IPRO served resources should respect ImplicitCacheTtlMs directive.

        Ported from the bash test which uses single requests with sleeps
        rather than polling.  The IPRO recording flow is sensitive to
        rapid repeated requests: the first request triggers the recorder
        and caches the resource, but aggressive polling can interfere with
        the async optimization pipeline.  We therefore mirror the original
        bash approach of sleeping before each single fetch.
        """
        ipro_root = "/mod_pagespeed_test/ipro"
        html_url = f"{ipro_root}/no-cache-control-header/ipro.html"
        resource_url = f"{ipro_root}/no-cache-control-header/test_image_dont_reuse.png"

        # Fetch HTML to initiate rewriting and caching of the image.
        html_response = secondary_client.get(html_url)
        assert_http_status(html_response, 200)

        # First IPRO resource request after a short wait: the resource
        # will have the full implicit cache TTL (max-age=333) once it has
        # been recorded.  Use fetch_until so we tolerate the initial
        # s-maxage=10 "not yet recorded" response, but match any max-age
        # value rather than demanding exactly 333 — the value may already
        # be counting down slightly by the time we see it.
        time.sleep(2)

        def has_implicit_ttl(r):
            cc = r.header("Cache-Control") or ""
            m = re.search(r"max-age=(\d+)", cc)
            return m and int(m.group(1)) > 300

        response_1 = secondary_client.fetch_until(
            resource_url,
            condition=has_implicit_ttl,
            timeout=30.0,
        )
        assert_http_status(response_1, 200)

        cache_control_1 = response_1.header("Cache-Control") or ""
        match_1 = re.search(r"max-age=(\d+)", cache_control_1)
        assert match_1, f"Expected max-age in Cache-Control, got: {cache_control_1}"
        max_age_1 = int(match_1.group(1))
        # The implicit TTL is 333s; allow a small window for elapsed time.
        assert max_age_1 <= 333, f"max-age should be <= 333, got {max_age_1}"
        assert max_age_1 > 300, f"max-age should be > 300, got {max_age_1}"

        # Second IPRO resource request: should be optimized and the TTL
        # should be reduced because more time has passed since recording.
        time.sleep(2)
        response_2 = secondary_client.fetch_until(
            resource_url,
            condition=lambda r: len(r.body) < 15000,
            timeout=30.0,
        )
        assert_http_status(response_2, 200)
        assert_file_size(response_2, "<", 15000, "Should be optimized")

        # TTL should be reduced (time has passed)
        cache_control_2 = response_2.header("Cache-Control") or ""
        match_2 = re.search(r"max-age=(\d+)", cache_control_2)
        assert match_2, f"Expected max-age in Cache-Control, got: {cache_control_2}"
        max_age_2 = int(match_2.group(1))

        # Should be less than original but still reasonable
        assert max_age_2 < 333, f"max-age should be reduced, got {max_age_2}"
        assert max_age_2 > 300, f"max-age should still be > 300, got {max_age_2}"


def _wait_for_quiescence(stats_snapshot, timeout: float = 30.0) -> None:
    """ipro_noop.sh: wait until curl_fetch_active_count is 0."""
    deadline = time.monotonic() + timeout
    while stats_snapshot().get("curl_fetch_active_count", 0) > 0:
        if time.monotonic() > deadline:
            pytest.fail(f"curl_fetch_active_count never reached 0 within {timeout}s")
        time.sleep(0.1)


@pytest.mark.requires_stats
class TestIproNoop:
    """Bash: Ipro optimization, iterating with Noop (ipro_noop.sh:15-76).

    PageSpeedNoop is excluded from the signature and stripped from the
    HTTP cache key: a second Noop value is served the same in-place
    result (W/"PSA-aj-" ETag, image/jpeg, no Vary) without a new fetch.

    The image enters the in-place cache by its plain URL: the response to a
    request with a PageSpeed query parameter is not recorded (see
    TestIproQueryParamsAreNotRecorded).
    """

    def test_noop_query_param_reuses_the_optimized_result(
        self, client: PageSpeedClient, example_root: str, stats_snapshot
    ):
        _wait_for_quiescence(stats_snapshot)
        time.sleep(2)
        first = random.randint(1, 10 ** 9)
        # An address of its own: an entry that another test made may be close
        # to its expiry, and its early renewal is a fetch too.
        plain = f"{example_root}/images/Puzzle.jpg?r={secrets.token_hex(8)}"
        url1 = f"{plain}&PageSpeedNoop={first}"
        url2 = f"{plain}&PageSpeedNoop={first + 1}"
        require_status_ok(client.get(plain), plain)
        client.fetch_until(
            url1,
            condition=lambda r: r.header("ETag").startswith('W/"PSA-aj-'),
            timeout=100.0,
            detail_fn=lambda r: f"etag={r.header('ETag')!r}",
        )
        fetches_before = settled_stats(stats_snapshot, ["http_fetches"]).get(
            "http_fetches", 0
        )
        second = client.get(url2)
        require_status_ok(second, url2)
        _wait_for_quiescence(stats_snapshot)
        fetches_after = stats_snapshot().get("http_fetches", 0)
        assert second.header("ETag").lower().startswith('w/"psa-aj-'), (
            f"{url2}: ETag {second.header('ETag')!r} is not the in-place result"
        )
        assert second.header("Content-Type").lower().startswith("image/jpeg"), (
            f"{url2}: Content-Type {second.header('Content-Type')!r}"
        )
        assert not second.header_values("Vary"), (
            f"{url2}: in-place result carries Vary {second.header_values('Vary')}"
        )
        assert fetches_after == fetches_before, (
            f"http_fetches moved {fetches_before} -> {fetches_after}: "
            "the Noop value reached the HTTP cache key"
        )


# IIS records such a request under its full URL.
@pytest.mark.not_iis
@pytest.mark.requires_stats
class TestIproQueryParamsAreNotRecorded:
    """A request with PageSpeed query parameters does not fill the in-place
    cache.

    Such a request is looked up under the URL without the parameters and its
    response is not recorded; only a request for that URL itself fills its
    entry.
    """

    _COUNTERS = ["ipro_not_in_cache", "ipro_recorder_resources"]

    def test_response_to_pagespeed_query_params_is_not_recorded(
        self, client: PageSpeedClient, example_root: str, stats_snapshot
    ):
        _wait_for_quiescence(stats_snapshot)
        plain = (f"{example_root}/images/Puzzle.jpg"
                 f"?r={random.randint(1, 10 ** 9)}")
        # Three PageSpeed query parameters.
        with_params = [
            f"{plain}&PageSpeed=noscript",
            f"{plain}&PageSpeedNoop=1",
            f"{plain}&PageSpeedFilters=%2Brecompress_jpeg",
        ]
        before = settled_stats(stats_snapshot, self._COUNTERS)
        for url in with_params:
            require_status_ok(client.get(url), url)
        # Time for a recording, had there been one, to reach the cache.
        time.sleep(2)
        after = settled_stats(stats_snapshot, self._COUNTERS)
        # Each of them is a lookup under the plain URL, and a miss ...
        assert_stat_delta(before, after, "ipro_not_in_cache", len(with_params))
        # ... and none of them is recorded.
        assert_stat_delta(before, after, "ipro_recorder_resources", 0)

        # So the plain URL's first request is still a miss, and its own
        # response is the one that is recorded.
        require_status_ok(client.get(plain), plain)
        final = settled_stats(stats_snapshot, self._COUNTERS)
        assert_stat_delta(after, final, "ipro_not_in_cache", 1)
        assert_stat_delta(after, final, "ipro_recorder_resources", 1)


def _child_exit_lines() -> int:
    """The "exit signal" lines in the Apache error log: one per child
    process that died."""
    # Same reading as test_apache_admin_leaf_not_found.py; test modules are
    # not imported as library code.
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    try:
        with open(path, "rb") as f:
            text = f.read().decode("utf-8", "replace")
    except OSError:
        out = subprocess.run(["sudo", "-n", "cat", path], capture_output=True)
        if out.returncode != 0:
            pytest.fail(f"cannot read {path}: {out.stderr!r}")
        text = out.stdout.decode("utf-8", "replace")
    return sum(1 for line in text.splitlines() if "exit signal" in line)


@pytest.mark.apache_only  # mod_lua handler, ErrorDocument, the Apache recorder filters
class TestIproErrorDocument:
    """A handler that goes on writing after its response is answered with
    the site's ErrorDocument: the client gets the ErrorDocument, and no
    server process exits.

    mod_pagespeed_test/ipro/error_document has "ErrorDocument 500" and hands
    *.lua to mod_lua (setup_apache_test.sh enables it).
    """

    def test_handler_writing_after_the_error_document_is_answered(
        self, client: PageSpeedClient, test_root: str
    ):
        # Recording is attached only on a cache miss: a key of its own keeps
        # an earlier run's entry out of the way.
        url = (f"{test_root}/ipro/error_document/keeps_writing.lua"
               f"?key={secrets.token_hex(8)}")
        exits_before = _child_exit_lines()
        response = client.get(url)
        assert_http_status(response, 500)
        assert "custom-500-error-document" in response.text, response.text[:300]
        # No server process exits while serving it.  The parent logs a
        # child's exit when it reaps it, about once a second.
        time.sleep(1.5)
        assert _child_exit_lines() == exits_before, "a child process exit was logged"


def _http09_get(host: str, port: int, target: str, timeout: float = 30.0) -> bytes:
    """Sends "GET <absolute url>" without a version and reads until the
    server closes: HTTP client libraries do not speak HTTP/0.9."""
    sock = socket.create_connection((host, port), timeout=timeout)
    try:
        sock.sendall(f"GET http://{host}:{port}{target}\r\n".encode("latin-1"))
        raw = b""
        while True:
            data = sock.recv(65536)
            if not data:
                break
            raw += data
        return raw
    finally:
        sock.close()


@pytest.mark.apache_only  # HTTP/0.9 responses of the Apache module
@pytest.mark.requires_stats
@pytest.mark.requires_fixture("flush_origin")
class TestIproHttp09:
    """A response sent without headers (HTTP/0.9) is not recorded in place.

    The same URL asked for over HTTP/1.1 is recorded as usual.  The flushing
    origin, reverse proxied at /mod_pagespeed_test/flush_origin/, serves a.jpg
    with "Cache-Control: max-age=600".
    """

    ROUTE = "/mod_pagespeed_test/flush_origin/a.jpg"
    COUNTERS = ["ipro_served", "ipro_recorder_inserted_into_cache"]

    def test_http09_response_is_not_recorded(self, client, stats_snapshot, server_config):
        target = f"{self.ROUTE}?r={secrets.token_hex(8)}"
        before = settled_stats(stats_snapshot, self.COUNTERS)
        first = _http09_get(server_config.host, server_config.port, target)
        # No status line and no headers: the image and nothing else.
        assert first.startswith(b"\xff\xd8"), first[:300]
        after_first = settled_stats(stats_snapshot, self.COUNTERS)
        assert_stat_delta(before, after_first, "ipro_recorder_inserted_into_cache", 0)

        second = client.get(target)
        require_status_ok(second, target)
        assert second.body.startswith(b"\xff\xd8"), second.body[:300]
        after_second = settled_stats(stats_snapshot, self.COUNTERS)
        assert_stat_delta(after_first, after_second, "ipro_served", 0)
        assert_stat_delta(
            after_first, after_second, "ipro_recorder_inserted_into_cache", 1)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
