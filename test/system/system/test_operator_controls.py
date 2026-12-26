#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""BlockPurges, IgnoreClientDirectives and the flush file on nginx, Apache and IIS.

test/system/operator_controls/cases.json says which host, directory and way
of purging gets which status, and where a client's no-transform counts; the
hosts are the lane fixture operator_vhosts, reached by name on
PAGESPEED_MODE_VHOSTS_PORT. One of them has EnableCachePurge off.
"""

import json
import os
import pathlib
import re
import subprocess
import time
from email.utils import parsedate_to_datetime
from typing import Any, Dict

import pytest

from pagespeed_test_framework.client import VhostClient

_CASES = json.loads(
    (pathlib.Path(__file__).resolve().parent.parent / "operator_controls" / "cases.json")
    .read_text(encoding="utf-8")
)
_CONSOLE_HEADERS = {"X-Requested-With": "XMLHttpRequest"}

pytestmark = pytest.mark.requires_fixture("operator_vhosts")


def _client(server_config, host: str) -> VhostClient:
    port = int(os.environ["PAGESPEED_MODE_VHOSTS_PORT"])
    return VhostClient(host, proxy_host=server_config.host, proxy_port=port)


def _purge_record(client: VhostClient) -> str:
    response = client.get("/pagespeed_admin/cache?purge_set=")
    assert response.status == 200, response.raw_headers
    return response.text


def _skip_other_servers(server_config, case: Dict[str, Any]) -> None:
    if _server(server_config) not in case.get("only", ["nginx", "apache", "iis"]):
        pytest.skip("the row holds for " + ", ".join(case["only"]))


def _server(server_config) -> str:
    if server_config.is_nginx:
        return "nginx"
    return "iis" if server_config.is_iis else "apache"


@pytest.mark.parametrize("case", _CASES["purges"], ids=lambda c: c["id"])
def test_purge(server_config, case: Dict[str, Any]):
    _skip_other_servers(server_config, case)
    client = _client(server_config, case["host"])
    before = _purge_record(client)
    if case["way"] == "method":
        response = client.purge(case["target"])
    else:
        response = client.post(
            "/pagespeed_admin/cache?purge=" + case["target"], headers=_CONSOLE_HEADERS
        )
    assert response.status == case["status"], (response.raw_headers, response.text)
    if case["status"] != 403:
        return
    assert "no-store" in response.header("Cache-Control"), response.raw_headers
    assert "BlockPurges" in response.text, response.text
    assert _purge_record(client) == before


def test_console_purge_where_purging_is_off(server_config):
    """The console names the directive that is missing, and purges nothing."""
    path = "/pagespeed_admin/cache?purge=/mod_pagespeed_example/images/Puzzle.jpg"
    client = _client(server_config, "operator-other-mode-off.example.com")
    before = _purge_record(client)
    response = client.post(path, headers=_CONSOLE_HEADERS)
    assert response.status == 200, response.raw_headers
    answer = json.loads(response.text)
    assert answer["success"] is False, answer
    assert "EnableCachePurge on" in answer["error"], answer
    assert _purge_record(client) == before


@pytest.mark.parametrize("case", _CASES["global_console_purges"], ids=lambda c: c["id"])
def test_purge_of_one_url_from_the_global_console(server_config, case: Dict[str, Any]):
    _skip_other_servers(server_config, case)
    client = _client(server_config, "operator-open.example.com")
    response = client.post(
        "/pagespeed_global_admin/cache?purge=" + case["target"], headers=_CONSOLE_HEADERS
    )
    assert response.status == case["status"], (response.raw_headers, response.text)
    assert ("BlockPurges" in response.text) == (case["status"] == 403), response.text


@pytest.mark.parametrize("case", _CASES["client_directives"], ids=lambda c: c["id"])
def test_client_directive(server_config, case: Dict[str, Any]):
    _skip_other_servers(server_config, case)
    client = _client(server_config, case["host"])
    plain = client.get(case["target"])
    assert plain.status == 200, plain.raw_headers
    assert "one two" in plain.text, plain.text
    response = client.get(case["target"], headers={"Cache-Control": case["cache_control"]})
    assert response.status == 200, response.raw_headers
    assert ("one two" in response.text) == case["optimized"], response.text


def _statistic(client: VhostClient, name: str) -> int:
    response = client.get("/pagespeed_admin/stats_json")
    assert response.status == 200, response.raw_headers
    return json.loads(response.text)["variables"][name]


def _flushed_at(client: VhostClient) -> int:
    """The time before which nothing in the cache is used, in seconds."""
    line = json.loads(_purge_record(client))["purge_set"].splitlines()[0]
    assert line.startswith("Global@"), line
    when = line[len("Global@"):]
    if re.fullmatch(r"-?\d+", when):
        return int(when) // 1000
    return int(parsedate_to_datetime(when).timestamp())


def _touch_flush_file(client: VhostClient) -> int:
    """Touches cache.flush in the host's own FileCachePath; returns its time."""
    config = client.get("/pagespeed_admin/config")
    assert config.status == 200, config.raw_headers
    found = re.search(r"FileCachePath \(\w+\)\s+(.+?)(?:\n|$)", json.loads(config.text)["config"])
    assert found, config.text
    flush_file = pathlib.Path(found.group(1).strip()) / "cache.flush"
    try:
        flush_file.touch()
        os.utime(flush_file)
    except PermissionError:
        subprocess.run(["sudo", "-n", "touch", str(flush_file)], check=True)
    return int(time.time())


def test_flush_file_works_where_every_purge_is_refused(server_config):
    client = _client(server_config, "operator-closed.example.com")
    blocked = _statistic(client, "purges_blocked")
    assert client.purge("/mod_pagespeed_example/*").status == 403
    assert _statistic(client, "purges_blocked") == blocked + 1
    before = _flushed_at(client)
    time.sleep(1.1)
    touched = _touch_flush_file(client)
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline and _flushed_at(client) <= before:
        time.sleep(0.5)
    assert touched - 2 <= _flushed_at(client) <= touched + 1

    # A purge of one URL afterwards leaves the flush in force.
    assert client.purge("/mod_pagespeed_example/images/Puzzle.jpg").status == 200
    time.sleep(6)
    assert client.get("/mod_pagespeed_example/images/Puzzle.jpg").status == 200
    assert touched - 2 <= _flushed_at(client) <= touched + 1


def test_config_page_lists_the_changed_defaults(server_config):
    client = _client(server_config, "operator-closed.example.com")
    config = client.get("/pagespeed_admin/config")
    assert config.status == 200, config.raw_headers
    changed = {row["name"]: row for row in json.loads(config.text)["changed_defaults"]}
    assert changed["BlockPurges"]["value"] == "method,whole", changed
    assert changed["IgnoreClientDirectives"] == {
        "name": "IgnoreClientDirectives", "value": "none", "default": "reload-files"
    }
    assert "HonorCsp" not in changed, changed


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
