#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The statistics page as Prometheus metrics: ?format=prometheus.

Runs against every server that has a statistics page. The full list of
metrics is a golden of the unit test; here it is about the page itself: the
headers, that the text is well formed, and that real traffic is counted.
"""

import os
import re
from typing import Dict

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status
from pagespeed_test_framework.client import VhostClient

QUERY = "?format=prometheus"
SAMPLE = re.compile(
    r"^(?P<name>pagespeed_module_[a-z0-9_]+)"
    r"(?P<labels>\{[a-z]+=\"(?:[^\"\\]|\\.)*\"(?:,[a-z]+=\"(?:[^\"\\]|\\.)*\")*\})?"
    r" (?P<value>[0-9]+(?:\.[0-9]+)?)$"
)
REWRITTEN = "/collapse_whitespace.html?PageSpeedFilters=collapse_whitespace"


def _scrape(client: PageSpeedClient, path: str):
    # No PageSpeed=off: on nginx and Envoy the page needs the module on.
    response = client.get(path + QUERY)
    assert_http_status(response, 200)
    return response


def _samples(text: str) -> Dict[str, float]:
    """Parses the text, and checks its form on the way."""
    samples: Dict[str, float] = {}
    types: Dict[str, str] = {}
    assert text.endswith("\n")
    for line in text.splitlines():
        if line.startswith("# HELP "):
            continue
        if line.startswith("# TYPE "):
            _, _, name, kind = line.split(" ")
            assert name not in types, f"{name} has two TYPE lines"
            types[name] = kind
            continue
        match = SAMPLE.match(line)
        assert match, f"not a sample: {line!r}"
        name = match["name"]
        family = re.sub(r"_(bucket|sum|count)$", "", name)
        assert types.get(name) in ("counter", "gauge") or (
            types.get(family) == "histogram"
        ), f"no TYPE for {line!r}"
        series = name + (match["labels"] or "")
        assert series not in samples, f"{series} appears twice"
        samples[series] = float(match["value"])
    return samples


class TestPrometheusMetrics:
    @pytest.fixture(autouse=True)
    def _statistics(self, server_config):
        if not server_config.stats_enabled:
            pytest.skip("statistics are off in this lane")

    def test_headers_and_form(self, client: PageSpeedClient, server_config):
        response = _scrape(client, server_config.stats_path)
        assert response.content_type == "text/plain; version=0.0.4; charset=utf-8"
        assert "no-store" in response.cache_control
        assert response.header("X-Content-Type-Options") == "nosniff"
        samples = _samples(response.text)
        info = [s for s in samples if s.startswith("pagespeed_module_info{")]
        assert len(info) == 1
        assert samples[info[0]] == 1
        assert samples["pagespeed_module_start_time_seconds"] > 1.7e9
        # Kept for tools/ci/check_prometheus_metrics.sh.
        out = os.environ.get("PAGESPEED_METRICS_OUT")
        if out:
            with open(out, "w", encoding="utf-8") as f:
                f.write(response.text)

    def test_the_page_without_the_parameter_is_still_json(
        self, client: PageSpeedClient, server_config
    ):
        response = client.get(server_config.stats_path)
        assert_http_status(response, 200)
        assert response.content_type.startswith("application/json")

    def test_a_rewritten_page_is_counted(self, client: PageSpeedClient, server_config):
        count = "pagespeed_module_html_rewrite_duration_seconds_count"
        total = "pagespeed_module_html_rewrites_total"
        before = _samples(_scrape(client, server_config.stats_path).text)
        assert_http_status(client.get(server_config.example_root + REWRITTEN), 200)

        def counted(response) -> bool:
            now = _samples(response.text)
            return now[total] > before[total] and now[count] > before[count]

        client.fetch_until(server_config.stats_path + QUERY, counted)

    def test_histograms_are_cumulative(self, client: PageSpeedClient, server_config):
        samples = _samples(_scrape(client, server_config.stats_path).text)
        name = "pagespeed_module_html_rewrite_duration_seconds"
        buckets = [v for s, v in samples.items() if s.startswith(name + "_bucket{")]
        assert len(buckets) > 5
        assert buckets == sorted(buckets)
        assert buckets[-1] == samples[name + "_count"]


@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("secondary_vhosts")
class TestPrometheusAccess:
    """The parameter changes the form of the answer, never who gets one."""

    ALLOWED = "everything-explicitly-allowed.example.com"
    REFUSED = "everything-explicitly-allowed-but-aliased.example.com"

    @pytest.mark.parametrize("page", ["statistics", "global_statistics"])
    def test_a_refused_host_stays_refused(self, vhost_client, server_config, page):
        path = server_config.stats_path.replace("statistics", page)
        assert_http_status(vhost_client(self.ALLOWED).get(path + QUERY), 200)
        plain = vhost_client(self.REFUSED).get(path)
        assert plain.status in (403, 404)
        metrics = vhost_client(self.REFUSED).get(path + QUERY)
        assert metrics.status == plain.status
        assert "pagespeed_module_" not in metrics.text


@pytest.mark.requires_fixture("operator_vhosts")
def test_a_refused_purge_is_counted_without_its_url(server_config):
    port = int(os.environ["PAGESPEED_MODE_VHOSTS_PORT"])
    client = VhostClient(
        "operator-closed.example.com", proxy_host=server_config.host, proxy_port=port
    )
    name = "pagespeed_module_purges_refused_total"
    page = "/pagespeed_admin/statistics"
    before = _samples(_scrape(client, page).text)[name]
    assert client.purge("/mod_pagespeed_example/?token=secret*").status == 403
    text = _scrape(client, page).text
    assert _samples(text)[name] == before + 1
    assert "token" not in text and "/mod_pagespeed_example" not in text


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
