#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The statistics tell a recycled worker process from a changed configuration.

Environment Variables:
    PAGESPEED_IIS_APPPOOL: the site's application pool (PageSpeedTestPool)
    PAGESPEED_IIS_SITE_CONFIG: the pagespeed.config the site reads
        (C:\\inetpub\\pagespeed_test\\pagespeed.config)
"""

import json
import os
import subprocess
import time

import pytest

from pagespeed_test_framework import assert_http_status

APPPOOL = os.environ.get("PAGESPEED_IIS_APPPOOL", "PageSpeedTestPool")
SITE_CONFIG = os.environ.get(
    "PAGESPEED_IIS_SITE_CONFIG", r"C:\inetpub\pagespeed_test\pagespeed.config"
)
APPCMD = os.path.join(
    os.environ.get("SystemRoot", r"C:\Windows"), "system32", "inetsrv", "appcmd.exe"
)


def _stats(client):
    response = client.get("/pagespeed_global_admin/stats_json")
    assert_http_status(response, 200)
    return json.loads(response.text)["variables"]


def _stats_once_changed(client, name, old, timeout=60.0):
    deadline = time.monotonic() + timeout
    while True:
        new = _stats(client)
        if new[name] != old[name]:
            return new
        assert time.monotonic() < deadline, f"{name} stays {old[name]}"
        time.sleep(0.5)


@pytest.mark.iis_only
@pytest.mark.slow
def test_a_recycle_is_a_start_and_a_changed_configuration_a_reload(client):
    if not os.path.exists(APPCMD) or not os.access(SITE_CONFIG, os.W_OK):
        pytest.skip("needs appcmd and the configuration of the site")
    old = _stats(client)
    result = subprocess.run(
        [APPCMD, "recycle", "apppool", f"/apppool.name:{APPPOOL}"],
        capture_output=True,
        text=True,
        timeout=120,
    )
    assert result.returncode == 0, result.stdout + result.stderr
    started = _stats_once_changed(client, "server_start_ms", old)
    assert started["server_start_ms"] > old["server_start_ms"]
    assert started["server_reload_generation"] == 0
    assert started["child_start_count"] == 1

    with open(SITE_CONFIG, "rb") as handle:
        original = handle.read()
    try:
        with open(SITE_CONFIG, "wb") as handle:
            handle.write(b"# changed by a test\r\n" + original)
        reloaded = _stats_once_changed(client, "server_reload_generation", started)
        assert reloaded["server_reload_generation"] == 1
        assert reloaded["server_start_ms"] == started["server_start_ms"]
        assert reloaded["process_start_ms"] > started["process_start_ms"]
    finally:
        with open(SITE_CONFIG, "wb") as handle:
            handle.write(original)
    # So that the next test does not meet this reload.
    _stats_once_changed(client, "server_reload_generation", reloaded)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
