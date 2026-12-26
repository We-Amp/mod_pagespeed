# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx: a file that a page names with an integrity hash keeps the origin's
bytes when nginx reads its configuration again.

An old worker sends the page before the reload, and a new worker sends the file
after it. A page that an old worker sends after the reload is not covered: a
worker that shuts down passes pages on without reading them.
"""

import os
import signal
import time

import pytest

from nginx.test_nginx_served_savings import RELOAD_TIMEOUT_S, _nginx_master_pid

DIRECTORY = "/mod_pagespeed_test/integrity_pins/reload/"
MARK = "Named with a hash"


def _reload(client) -> set:
    """Reads the configuration again, and returns when only new workers take
    requests: the ids of the old ones."""
    # No page: that would name its file again. Not optimized: a stored copy has
    # the headers of the process that stored it.
    probe = "/mod_pagespeed_test/integrity_pins/plain.css?PageSpeed=off"
    before = {client.get(probe).header("X-Server-Process") for _ in range(20)}
    os.kill(_nginx_master_pid(), signal.SIGHUP)
    deadline = time.monotonic() + RELOAD_TIMEOUT_S
    in_a_row = 0
    while in_a_row < 20:
        assert time.monotonic() < deadline, "the old workers still take requests"
        process = client.get(probe).header("X-Server-Process")
        assert process, "no process id"
        in_a_row = in_a_row + 1 if process not in before else 0
        if not in_a_row:
            time.sleep(0.2)
    return before


@pytest.mark.nginx_only
@pytest.mark.slow
@pytest.mark.timeout(400)
def test_a_reload_keeps_the_files_that_pages_name(client):
    client.fetch_until(
        DIRECTORY + "before.js",
        condition=lambda r: r.status == 200 and MARK not in r.text,
        timeout=60.0,
    )
    page = client.get(DIRECTORY + "before.html")
    assert page.status == 200 and "integrity=" in page.text
    assert MARK in client.get(DIRECTORY + "before.js").text

    assert page.header("X-Server-Process") in _reload(client)
    # A new worker answers now. The process id of this answer does not tell it:
    # the stored original has the headers of the worker that stored it.
    response = client.get(DIRECTORY + "before.js")
    assert response.status == 200 and MARK in response.text, response.text


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
