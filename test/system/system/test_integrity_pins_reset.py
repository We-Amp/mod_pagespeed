#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A cleared cache does not change what a sent page was promised: a file that
the page names with an integrity hash keeps the bytes of the origin.

A browser can ask for the file long after it received the page, so the page is
requested once, before all of the resets. A restart of the server after its
cache files were deleted is not covered.
"""

import base64
import hashlib
import os
import pathlib
import shutil
import time
import uuid

import pytest

from pagespeed_test_framework import require_status_ok

VHOST = "purge.example.com"
PINNED = "/* Named with a hash. */\n.pinned   {   color:   MediumPurple;   }\n"
PLAIN = "/* Named without a hash. */\n.plain   {   color:   MediumPurple;   }\n"
MARK = "Named with"


def _cache_dir(server_config) -> pathlib.Path:
    """The FileCachePath of the virtual host, next to the one of the main host."""
    main = pathlib.Path(server_config.cache_dir)
    found = [d for d in main.parent.glob("*purge") if (d / "integrity-pins.v2").is_file()]
    assert len(found) == 1, (main, found)
    return found[0]


def _console(client, server_config, cache_dir):
    response = client.post(
        f"{server_config.global_admin_path}/cache?purge=*",
        headers={"X-Requested-With": "XMLHttpRequest"},
    )
    require_status_ok(response, "purge of the whole cache in the console")


def _flush_file(client, server_config, cache_dir):
    # The server compares whole seconds.
    time.sleep(1.1)
    (cache_dir / "cache.flush").touch()


def _delete_files(client, server_config, cache_dir):
    for entry in cache_dir.iterdir():
        if entry.is_dir():
            shutil.rmtree(entry, ignore_errors=True)
        else:
            entry.unlink(missing_ok=True)
    assert not (cache_dir / "integrity-pins.v2").exists()
    # The server still has copies in memory.
    _console(client, server_config, cache_dir)


@pytest.mark.slow
@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("secondary_vhosts", "doc_root_scratch")
@pytest.mark.timeout(600)
def test_a_cleared_cache_keeps_the_files_that_pages_name(vhost_client, doc_root, server_config):
    client = vhost_client(VHOST)
    name = f"integrity_{uuid.uuid4().hex}"
    directory = doc_root / "purge" / name
    digest = base64.b64encode(hashlib.sha384(PINNED.encode()).digest()).decode()
    files = {
        "pinned.css": PINNED,
        "plain.css": PLAIN,
        "page.html": (
            "<!doctype html><html><head><title>Reset</title>"
            f'<link rel="stylesheet" href="pinned.css" integrity="sha384-{digest}">'
            '<link rel="stylesheet" href="plain.css"></head><body></body></html>'
        ),
    }

    def optimized(response) -> bool:
        return response.status == 200 and MARK not in response.text

    directory.mkdir(parents=True)
    try:
        for file_name, body in files.items():
            (directory / file_name).write_text(body)
        for file_name in ("pinned.css", "plain.css"):
            client.fetch_until(f"/{name}/{file_name}", condition=optimized, timeout=60.0)
        require_status_ok(client.get(f"/{name}/page.html"), "the page")
        assert client.get(f"/{name}/pinned.css").text == PINNED

        # Last the one that deletes the file _cache_dir looks for.
        for reset in (_console, _flush_file, _delete_files):
            reset(client, server_config, _cache_dir(server_config))
            # The other file shows that the cache was cleared, and then that
            # files are optimized again.
            cleared = False
            again = 0
            deadline = time.monotonic() + 90
            while again < 40:
                assert time.monotonic() < deadline, (reset.__name__, cleared, again)
                response = client.get(f"/{name}/pinned.css")
                assert response.status == 200, (reset.__name__, response.status)
                assert response.text == PINNED, (reset.__name__, cleared, again)
                if not optimized(client.get(f"/{name}/plain.css")):
                    cleared = True
                    again = 0
                elif cleared:
                    again += 1
    finally:
        shutil.rmtree(directory, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
