#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A file that a page names with an integrity hash is served unchanged.

The files are optimized in place first. Then one server process sends the
page, and from then on every other process sends the origin's bytes: a browser
asks for the files over other connections while it still receives the page.
"""

import base64
import hashlib
import os
import re
import time
import uuid

import pytest

DIRECTORY = "/mod_pagespeed_test/integrity_pins/"
HASH = re.compile(r"sha384-[A-Za-z0-9+/=]+")
# In the order of their hashes in the page.
FILES = ["module.js", "style.css", "preload.js", "script.js"]


def _get(client, path) -> tuple:
    """The response, and the id of the process that answered.

    From the access log that the nginx and Apache setups keep for this
    directory. A header would not tell: a stored file has the headers of the
    process that stored it. The IIS and Envoy setups have no such log.
    """
    probe = uuid.uuid4().hex
    response = client.get(path, headers={"X-Lane-Probe": probe})
    path_of_log = os.environ.get("PAGESPEED_INTEGRITY_PINS_LOG")
    if not path_of_log:
        return response, ""
    # The server writes the line after it has sent the response.
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        with open(path_of_log) as log:
            for line in log:
                if line.endswith(f" {probe}\n"):
                    return response, line.split()[0]
        time.sleep(0.05)
    pytest.fail(f"no line in {path_of_log} for {path}")


def _digest(response) -> str:
    return "sha384-" + base64.b64encode(hashlib.sha384(response.body).digest()).decode()


@pytest.mark.timeout(300)
def test_every_process_serves_the_original_once_a_page_is_sent(client, server_config):
    hashes = dict(zip(FILES, HASH.findall(client.get(DIRECTORY + "page.html?PageSpeed=off").text)))
    assert len(hashes) == len(FILES), hashes

    # Before the page, the files are optimized like any other. (The server
    # starts with an empty cache, and nothing else asks for this page.)
    for name in FILES + ["plain.css"]:
        client.fetch_until(
            DIRECTORY + name,
            condition=lambda r: r.status == 200 and "Named" not in r.text,
            timeout=60.0,
        )

    page, sender = _get(client, DIRECTORY + "page.html")
    assert page.status == 200
    others = set()
    for _ in range(40):
        for name in FILES:
            response, process = _get(client, DIRECTORY + name)
            assert response.status == 200, (name, response.status)
            assert _digest(response) == hashes[name], (
                name,
                response.text,
                sender,
                process,
            )
            if process != sender:
                others.add(process)
        if others:
            break
    # A file that is named without a hash loses nothing.
    assert "Named" not in client.get(DIRECTORY + "plain.css").text

    if server_config.server_type in ("iis", "envoy"):
        return
    if os.environ.get("PAGESPEED_NGINX_WORKER_PROCESSES") == "1":
        pytest.skip(
            "the setup runs one nginx worker: it served the right files, but no "
            "other process can answer (PAGESPEED_NGINX_WORKER_PROCESSES=1)"
        )
    assert sender, "PAGESPEED_INTEGRITY_PINS_LOG is not set"
    assert others, "every request was served by the process that sent the page"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
