#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx: the module never creates the optimizer worker's cache volume.

The worker publishes a size for which there is no volume file, only a file of
another name beside it, as after a change of the cache size that is not
finished. nginx starts and serves, makes no volume file of its own, and uses
the worker again once the worker has created its volume. The statistics the
admin console reads say both.

The case restarts the suite's own nginx and the worker, so its name sorts
after the other modules, except test_nginx_zz_served_savings_restart.py.

Needs the lane fixture daemon_arm (PAGESPEED_DAEMON_LANE=1 or require) and
PAGESPEED_DAEMON_VOLUME, the module's DaemonVolumePath.
"""

import glob
import os
import re
import subprocess
import time

import pytest

from nginx.test_nginx_served_savings import restart_nginx
from pagespeed_test_framework import PageSpeedClient

HOST = "daemon-a.example.test"
DEADLINE_S = 120.0


def _env(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        pytest.fail(f"lane fixture daemon_arm is provided but {name} is not set")
    return value


def _get(client: PageSpeedClient, path: str):
    return client.get(path, headers={"Host": HOST})


def _volume_state(client: PageSpeedClient) -> dict:
    """The optimizer_volume_* gauges, which every server of nginx shares."""
    response = _get(client, "/pagespeed_statistics")
    found = dict(re.findall(r'"optimizer_volume_(\w+)":\s*(\d+)', response.text))
    assert len(found) == 5, (response.status, found, response.text[:500])
    return {name: int(value) for name, value in found.items()}


# Two waits, of DEADLINE_S and twice that, a restart of nginx and one of the worker.
@pytest.mark.timeout(600)
@pytest.mark.nginx_only
@pytest.mark.requires_module
@pytest.mark.requires_fixture("daemon_arm")
def test_a_missing_worker_volume_is_not_created_by_nginx():
    client = PageSpeedClient("127.0.0.1", int(_env("PAGESPEED_DAEMON_SITE_PORT_A")))
    stem = _env("PAGESPEED_DAEMON_VOLUME")
    restart_worker = _env("PAGESPEED_DAEMON_RESTART")

    def volumes():
        return sorted(p for p in glob.glob(f"{stem}-[0-9]*") if os.path.isfile(p))

    before = volumes()
    assert len(before) == 1, before
    other = before[0][:-4] + ("0000" if before[0][-4:] != "0000" else "1111")
    os.rename(before[0], other)

    try:
        restart_nginx(client, "/plain.css")
        # Longer than the module's 30 seconds between two looks at the worker, so
        # that it also tries to open the volume while it serves.
        deadline = time.monotonic() + 40
        while time.monotonic() < deadline:
            response = _get(client, "/plain.css")
            assert response.status == 200
            assert response.header("Age") == "", dict(response.headers)
            assert volumes() == [other]
            time.sleep(1)
        state = _volume_state(client)
        assert state["failed_ms"] > 0, state
        assert state["failing_since_ms"] > 0, state
        assert state["attached_ms"] == 0, state
        assert state["gave_up_ms"] == 0, state

        result = subprocess.run([restart_worker], capture_output=True, text=True, timeout=60)
        assert result.returncode == 0, (result.stdout, result.stderr)
        assert before[0] in volumes()
        client.fetch_until(
            "/plain.css",
            condition=lambda r: r.status == 200 and r.header("Age") != "",
            timeout=DEADLINE_S,
            headers={"Host": HOST},
        )
        # Each worker process says so once a request reaches it. A failure
        # nobody repeats is over after three minutes (kStaleMs).
        deadline = time.monotonic() + DEADLINE_S + 120
        while True:
            assert _get(client, "/plain.css").status == 200
            state = _volume_state(client)
            if state["attached_ms"] > state["failed_ms"] and (
                state["failing_since_ms"] == 0
                or state["attached_ms"] >= state["failed_ms"] + 180_000
            ):
                break
            assert time.monotonic() < deadline, state
            time.sleep(0.5)
    finally:
        # The volume is the lane's: without a new one from the worker it gets
        # its name back, otherwise the old file goes.
        if not os.path.exists(before[0]):
            os.rename(other, before[0])
        elif os.path.exists(other):
            os.remove(other)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
