#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Agent-class counting (AgentClassCounters, on by default) on Envoy.

Envoy has no HTML cache, yet each HTML page response (a 200 of an HTML type)
counts once by the client's User-Agent: a known AI agent in
daemon_html_agent_class_c3, anything else in daemon_html_agent_class_c4.
Other responses count nothing.
"""

import time
from typing import Dict

import pytest

from pagespeed_test_framework import PageSpeedClient

GPTBOT = "Mozilla/5.0 (compatible; GPTBot/1.2; +https://openai.com/gptbot)"
BROWSER = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/131.0.0.0 Safari/537.36")
CLASSES = ("daemon_html_agent_class_c1", "daemon_html_agent_class_c3",
           "daemon_html_agent_class_c4")


def _deltas(client: PageSpeedClient, server_config, url: str, user_agent: str) -> Dict[str, int]:
    stats_args = {"stats_path": server_config.stats_path, "disable_pagespeed": False}
    before = client.get_statistics(**stats_args)
    response = client.get(f"{url}?agent_class={time.time()}", headers={"User-Agent": user_agent})
    assert response.status == 200, url
    after = client.get_statistics(**stats_args)
    return {name: after.get(name, 0) - before.get(name, 0) for name in CLASSES}


@pytest.mark.envoy_only
@pytest.mark.requires_stats
class TestEnvoyAgentClassCounters:
    def test_a_known_agent_page_counts_in_c3(self, client: PageSpeedClient, server_config,
                                             example_root: str):
        got = _deltas(client, server_config, f"{example_root}/collapse_whitespace.html", GPTBOT)
        assert got == {"daemon_html_agent_class_c1": 0, "daemon_html_agent_class_c3": 1,
                       "daemon_html_agent_class_c4": 0}

    def test_a_browser_page_counts_in_c4(self, client: PageSpeedClient, server_config,
                                         example_root: str):
        got = _deltas(client, server_config, f"{example_root}/collapse_whitespace.html", BROWSER)
        assert got == {"daemon_html_agent_class_c1": 0, "daemon_html_agent_class_c3": 0,
                       "daemon_html_agent_class_c4": 1}

    def test_an_image_counts_nothing(self, client: PageSpeedClient, server_config,
                                     example_root: str):
        got = _deltas(client, server_config, f"{example_root}/images/Beach.jpg", GPTBOT)
        assert all(v == 0 for v in got.values()), got


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
