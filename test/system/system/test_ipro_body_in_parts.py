#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""In-place optimization of a proxied stylesheet that arrives in parts.

The host strip-agent.example.com (lane fixture strip_echo) proxies
/strip_echo/ to the origin this module starts. That origin sends the headers
and the body at once, the headers some time ahead of the body, or the body in
two parts. The server compresses the answer for a client that accepts gzip.
However the parts arrive, the stylesheet is optimized at its own address.
"""

import os
import secrets
import threading
import time
from http.server import BaseHTTPRequestHandler
from urllib.parse import urlsplit

import pytest

from pagespeed_test_framework.client import VhostClient
from pagespeed_test_framework.closing_origin import ClosingOrigin

pytestmark = pytest.mark.requires_fixture("strip_echo")

HOST = "strip-agent.example.com"
CSS = b"/* a comment */\n" + b"".join(
    b".rule-%d {   color:   #0000ff;   }\n" % i for i in range(600))
PAUSE_S = 0.2


class _Origin(BaseHTTPRequestHandler):
    """/in_parts/<whole|headers_first|two_parts>/<name>"""

    protocol_version = "HTTP/1.1"

    def do_GET(self):  # noqa: N802 (http.server naming)
        how = urlsplit(self.path).path.split("/")[2]
        head = (b"HTTP/1.1 200 OK\r\nContent-Type: text/css\r\n"
                b"Cache-Control: public, max-age=600\r\n"
                b"Content-Length: %d\r\n\r\n" % len(CSS))
        parts = {
            "whole": [head + CSS],
            "headers_first": [head, CSS],
            "two_parts": [head + CSS[:9000], CSS[9000:]],
        }[how]
        for i, part in enumerate(parts):
            if i > 0:
                time.sleep(PAUSE_S)
            self.wfile.write(part)
            self.wfile.flush()

    def log_message(self, *args):  # quiet
        pass


@pytest.fixture(scope="module", autouse=True)
def origin():
    server = ClosingOrigin(
        ("127.0.0.1", int(os.environ["PAGESPEED_STRIP_ECHO_PORT"])), _Origin)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        yield server
    finally:
        server.shutdown()
        server.server_close()


@pytest.mark.parametrize("use_gzip", [True, False], ids=["gzip", "identity"])
@pytest.mark.parametrize("how", ["whole", "headers_first", "two_parts"])
def test_a_stylesheet_in_parts_is_optimized_in_place(how, use_gzip):
    client = VhostClient(
        HOST, "127.0.0.1", int(os.environ["PAGESPEED_STRIP_TAGS_PORT"]))
    client.fetch_until(
        f"/strip_echo/in_parts/{how}/{secrets.token_hex(8)}.css",
        condition=lambda r: (
            r.status == 200 and b"a comment" not in r.body
            and b".rule-599{color:" in r.body),
        use_gzip=use_gzip,
        timeout=20.0,
        detail_fn=lambda r: (
            f"Content-Encoding={r.header('Content-Encoding')!r} "
            f"{len(r.body)} bytes, {r.body[:60]!r}"),
    )


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
