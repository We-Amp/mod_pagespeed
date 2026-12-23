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
import re

import pytest

DIRECTORY = "/mod_pagespeed_test/integrity_pins/"
HASH = re.compile(r"sha384-[A-Za-z0-9+/=]+")
# In the order of their hashes in the page.
FILES = ["module.js", "style.css", "preload.js", "script.js"]


def _process(response) -> str:
    """The process that answered, as the nginx and Apache setups tell for this
    directory: its id, or a mod_unique_id value, which has 4 bytes of time and
    then 10 random bytes that a child process keeps."""
    return response.header("X-Server-Process") or (response.header("X-Unique-Id") or "")[6:18]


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

    page = client.get(DIRECTORY + "page.html")
    assert page.status == 200
    sender = _process(page)
    others = set()
    for _ in range(40):
        for name in FILES:
            response = client.get(DIRECTORY + name)
            assert response.status == 200, (name, response.status)
            assert _digest(response) == hashes[name], (
                name,
                response.text,
                sender,
                _process(response),
            )
            if _process(response) != sender:
                others.add(_process(response))
        if others:
            break
    # The IIS and Envoy setups do not tell the process.
    if server_config.server_type not in ("iis", "envoy"):
        assert sender, dict(page.headers)
        assert others, "every request was served by the process that sent the page"

    # A file that is named without a hash loses nothing.
    assert "Named" not in client.get(DIRECTORY + "plain.css").text


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
