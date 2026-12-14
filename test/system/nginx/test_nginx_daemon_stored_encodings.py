#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx daemon lane: stored encodings follow a changed origin file.

With DaemonServeStoredEncodings on, a request that accepts gzip or brotli is
answered with the stored coded copy of an optimized stylesheet, script or SVG
image. When the origin file changes, those coded copies must be rebuilt along
with the uncoded one: a coded copy left from the old file would keep serving
the old content to every browser that accepts it.

daemon-encodings.example.com (run_nginx_tests.sh) serves /daemon_encodings/
with a freshness of a few seconds and compresses nothing itself, so a coded
response there is a stored copy. For a stylesheet, a script and an SVG image,
each under a name of its own for this run, this checks on the wire under
nginx with the worker running that

  * the identity, gzip and brotli requests are all answered from the cache
    (the cache's Age header), the coded ones with the coding asked for;
  * after the file is rewritten and its freshness has run out, all three are
    answered from the cache again with the new content, and none of them
    with the old.

Needs the lane fixtures rule_packs, daemon_arm and doc_root_scratch
(PAGESPEED_DAEMON_LANE=1 or require); other lanes skip it.
"""

import os
import time
import uuid

import pytest

from pagespeed_test_framework import VhostClient
from pagespeed_test_framework.daemon_html_conformance import Response as ReceivedResponse
from pagespeed_test_framework.daemon_html_conformance import decode_body

pytestmark = [
    pytest.mark.timeout(600),
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("rule_packs", "daemon_arm", "doc_root_scratch"),
]

HOST = "daemon-encodings.example.com"
DIRECTORY = "daemon_encodings"
# The freshness run_nginx_tests.sh gives the files, in seconds.
FRESHNESS_S = 10
# Added to every wait on that freshness: Age and freshness are whole
# seconds, and a store lands a little after the request that caused it.
MARGIN_S = 4
# How long the worker has to store a file's copies, and to rebuild them.
STORE_DEADLINE_S = 180.0
POLL_S = 1.0
CODINGS = ("identity", "gzip", "br")
# Repeated so the coded copies are worth keeping.
REPEAT = 60


def _stylesheet(marker: str) -> bytes:
    # Distinct rules, so a minifier has none to merge.
    return "".join(
        f".{marker}-{i} {{ color: #13579b; padding: 0 1px 2px {i}px; }}\n" for i in range(REPEAT)
    ).encode()


def _script(marker: str) -> bytes:
    line = f'window.lane = (window.lane || "") + "{marker}";\n'
    return line.encode() * REPEAT


def _svg(marker: str) -> bytes:
    text = f'  <text x="1" y="12">{marker}</text>\n' * REPEAT
    return (
        '<svg xmlns="http://www.w3.org/2000/svg" width="100" height="20">\n'
        f"{text}</svg>\n"
    ).encode()


FILES = (
    ("css", _stylesheet),
    ("js", _script),
    ("svg", _svg),
)


@pytest.fixture(scope="module")
def site(server_config) -> VhostClient:
    raw = os.environ.get("PAGESPEED_RULE_PACKS_PORT")
    if not raw:
        pytest.fail("lane fixture rule_packs is provided but PAGESPEED_RULE_PACKS_PORT is not set")
    return VhostClient(HOST, proxy_host=server_config.host, proxy_port=int(raw))


def _fetch(site, path, coding):
    response = site.get(path, headers={"Accept-Encoding": coding, "Accept": "*/*"})
    if response.status != 200:
        return response, b""
    # decode_body reads every header line, so hand it the lines as received.
    lines = response.raw_headers or list(response.headers.items())
    body = decode_body(ReceivedResponse(response.status, lines, response.body))
    return response, body


def _from_the_cache_with(site, path, marker, stale_marker=None):
    """Waits until every coding is answered from the cache with `marker` in the
    body and the coding asked for; fails at once if one is answered from the
    cache with `stale_marker` in the body."""
    deadline = time.monotonic() + STORE_DEADLINE_S
    pending = set(CODINGS)
    seen = {}
    while pending and time.monotonic() < deadline:
        for coding in sorted(pending):
            response, body = _fetch(site, path, coding)
            cached = response.status == 200 and bool(response.header("Age"))
            got = response.header("Content-Encoding") or "identity"
            seen[coding] = (response.status, response.header("Age"), got, len(body))
            if cached and stale_marker is not None:
                assert stale_marker.encode() not in body, (
                    f"{path} ({coding}) was answered from the cache with the "
                    f"old content after the file changed: {seen[coding]}"
                )
            if cached and marker.encode() in body and got == coding:
                pending.discard(coding)
        if pending:
            time.sleep(POLL_S)
    assert not pending, f"{path}: not answered from the cache with {marker} for {sorted(pending)}: {seen}"


@pytest.mark.parametrize("extension,content", FILES, ids=[e for e, _ in FILES])
def test_stored_encodings_follow_a_changed_origin_file(site, doc_root, extension, content):
    directory = doc_root / DIRECTORY
    directory.mkdir(exist_ok=True)
    name = f"enc-{uuid.uuid4().hex[:12]}.{extension}"
    path = f"/{DIRECTORY}/{name}"
    old = f"lane-old-{uuid.uuid4().hex[:8]}"
    new = f"lane-new-{uuid.uuid4().hex[:8]}"

    (directory / name).write_bytes(content(old))
    _from_the_cache_with(site, path, old)
    # A copy of the old file can still be under way when the wait above ends:
    # a request whose copy expired during the polling asks for a refresh, and
    # that refresh may read the file and store its copies later. Were the file
    # rewritten before such a refresh read it, a fresh copy of the old content
    # could land after the rewrite and fail the stale check below for a reason
    # that is not the one under test. So nothing is requested for one more
    # freshness period (plus the margin), and any refresh started before it
    # has read and stored the old file by then.
    time.sleep(FRESHNESS_S + MARGIN_S)

    (directory / name).write_bytes(content(new))
    # Past the freshness of every stored copy of the old file, so from here on
    # a cached answer with the old content is a copy that was not rebuilt.
    time.sleep(FRESHNESS_S + MARGIN_S)
    _from_the_cache_with(site, path, new, stale_marker=old)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
