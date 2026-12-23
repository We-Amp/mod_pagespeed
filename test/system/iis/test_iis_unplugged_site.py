# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""IIS: a site with PageSpeed unplugged is served by IIS alone.

Once the lane's main site and once its optimizer site, which share an
application pool; the latter needs the lane's optimizer worker.
"""

import http.client
import re

import pytest

from iis.test_iis_stopped_service_status import (
    APPCMD,
    APPPOOL,
    SITE_CONFIG,
    _get,
    _LaneWorkerUnderTest,
    _recycle_pool,
    _run,
    _wait_until_serving,
)


def _worker_processes() -> set:
    """Those of the lane's pool; the process of before a recycle may linger."""
    out = _run([APPCMD, "list", "wp", f"/apppool.name:{APPPOOL}"])
    return set(re.findall(r'WP "(\d+)"', out.stdout))


@pytest.mark.iis_only
@pytest.mark.slow
@pytest.mark.parametrize("connected", [False, True], ids=["alone", "optimizer"])
def test_an_unplugged_site_is_served_by_iis(server_config, example_root, connected):
    port, config_path = server_config.port, SITE_CONFIG
    if connected:
        reason = _LaneWorkerUnderTest.available()
        if reason is not None:
            pytest.skip(reason)
        port = _LaneWorkerUnderTest.port_from_env()
        config_path = _LaneWorkerUnderTest(port).config_path
    try:
        with open(config_path, "rb") as handle:
            original = handle.read()
    except OSError:
        pytest.skip(f"site config {config_path} not readable")
    # Without the byte order mark a Windows editor may leave.
    config = original.removeprefix(b"\xef\xbb\xbf")
    unplugged, changed = re.subn(rb"(?mi)^pagespeed[ \t]+on[ \t\r]*$", b"pagespeed unplugged", config)
    if not changed:
        unplugged = b"pagespeed unplugged\n" + config
    file = f"{example_root}/combine_javascript1.js"
    page = f"{example_root}/extend_cache.html"
    ports = {port, server_config.port}
    try:
        with open(config_path, "wb") as handle:
            handle.write(unplugged)
        _recycle_pool()
        for each in ports:
            _wait_until_serving("127.0.0.1", each, file)
        before = _worker_processes()
        assert before
        for _ in range(5):
            for each in ports:
                assert _get("127.0.0.1", each, file).status == 200
            answer = _get("127.0.0.1", port, page)
            assert answer.status == 200
            assert answer.getheader("X-Page-Speed") is None
            assert answer.getheader("X-Mod-Pagespeed") is None
            connection = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
            try:
                # IIS answers the purge, whatever it says.
                connection.request("PURGE", file)
                connection.getresponse().read()
            finally:
                connection.close()
        assert _worker_processes() <= before, "a worker process was replaced"
    finally:
        with open(config_path, "wb") as handle:
            handle.write(original)
        _recycle_pool()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
