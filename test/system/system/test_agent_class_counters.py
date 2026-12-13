#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Agent-class counting (AgentClassCounters, on by default) on Apache and nginx.

Uses the name-based virtual hosts of the "daemon_html_report" lane fixture:

  daemon-html-nolib.example.com    neither DaemonHtmlCache nor the optimizer
  daemon-html-off.example.com      DaemonHtmlCache off, written out
  daemon-html-nocount.example.com  no optimizer, AgentClassCounters off
  daemon-html-psoff.example.com    no optimizer, PageSpeed off

Each HTML page response (a 200 of an HTML type) counts once by the client's
User-Agent: a known AI agent in daemon_html_agent_class_c3, anything else in
daemon_html_agent_class_c4. Nothing else is counted, no HTML cache work
happens (daemon_html_evaluated stays put). A HEAD, PageSpeed off and
AgentClassCounters off count nothing.
"""

import os
import time
from typing import Dict

import pytest

from pagespeed_test_framework import VhostClient

NOLIB_HOST = "daemon-html-nolib.example.com"
OFF_HOST = "daemon-html-off.example.com"
NOCOUNT_HOST = "daemon-html-nocount.example.com"
PSOFF_HOST = "daemon-html-psoff.example.com"
PAGE = "/daemon_html/plain.html"
GPTBOT = "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)"
BROWSER = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/131.0.0.0 Safari/537.36")
CLASSES = ("daemon_html_agent_class_c1", "daemon_html_agent_class_c3",
           "daemon_html_agent_class_c4")

_STATS_ARGS: Dict[str, object] = {}


@pytest.fixture(autouse=True)
def _stats_args(server_config):
    if not server_config.stats_enabled:
        pytest.skip("Statistics not enabled (set PAGESPEED_STATS_ENABLED=1)")
    _STATS_ARGS["stats_path"] = server_config.stats_path
    # nginx admin endpoints do not work with ?PageSpeed=off.
    _STATS_ARGS["disable_pagespeed"] = not server_config.is_nginx


def _site(host: str) -> VhostClient:
    return VhostClient(host, "localhost", int(os.environ["PAGESPEED_RULE_PACKS_PORT"]))


def _stats(site: VhostClient) -> Dict[str, int]:
    args = dict(_STATS_ARGS)
    args["stats_path"] = str(args["stats_path"]).replace("statistics", "global_statistics")
    return {
        name: value
        for name, value in site.get_statistics(**args).items()
        if name.startswith("daemon_html_")
    }


def _deltas(site: VhostClient, path: str, user_agent: str, status: int = 200,
            method: str = "GET") -> Dict[str, int]:
    # The global statistics, read through a host that has PageSpeed on: they
    # take every host's counts (per-host statistics or not), and an off
    # host's own admin pages may be off with it.
    stats_site = _site(NOLIB_HOST)
    before = _stats(stats_site)
    url = f"{path}?agent_class={time.time()}"
    headers = {"User-Agent": user_agent}
    response = site.head(url, headers=headers) if method == "HEAD" else site.get(url, headers=headers)
    assert response.status == status, path
    after = _stats(stats_site)
    return {name: after.get(name, 0) - before.get(name, 0)
            for name in CLASSES + ("daemon_html_evaluated",)}


@pytest.mark.requires_fixture("daemon_html_report")
class TestAgentClassCounters:
    @pytest.mark.parametrize("host", [NOLIB_HOST, OFF_HOST])
    def test_a_known_agent_page_counts_in_c3(self, host: str):
        got = _deltas(_site(host), PAGE, GPTBOT)
        assert got == {"daemon_html_agent_class_c1": 0, "daemon_html_agent_class_c3": 1,
                       "daemon_html_agent_class_c4": 0, "daemon_html_evaluated": 0}

    @pytest.mark.parametrize("host", [NOLIB_HOST, OFF_HOST])
    def test_a_browser_page_counts_in_c4(self, host: str):
        got = _deltas(_site(host), PAGE, BROWSER)
        assert got == {"daemon_html_agent_class_c1": 0, "daemon_html_agent_class_c3": 0,
                       "daemon_html_agent_class_c4": 1, "daemon_html_evaluated": 0}

    def test_only_html_pages_count(self):
        site = _site(NOLIB_HOST)
        # Not HTML, and not a 200.
        for path, status in (("/mod_pagespeed_example/images/Beach.jpg", 200),
                             ("/daemon_html/absent.html", 404)):
            got = _deltas(site, path, GPTBOT, status)
            assert all(v == 0 for v in got.values()), (path, got)

    def test_a_head_counts_nothing(self):
        got = _deltas(_site(NOLIB_HOST), PAGE, GPTBOT, method="HEAD")
        assert all(v == 0 for v in got.values()), got

    @pytest.mark.parametrize("host", [NOCOUNT_HOST, PSOFF_HOST])
    def test_counting_off_or_pagespeed_off_counts_nothing(self, host: str):
        got = _deltas(_site(host), PAGE, GPTBOT)
        assert all(v == 0 for v in got.values()), got


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
