#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx daemon lane: a file keeps the headers its origin sets.

daemon-purge.example.com (run_nginx_tests.sh) proxies to an origin this file
starts (PAGESPEED_DAEMON_PURGE_ORIGIN_PORT). It checks, on the wire under nginx
with the optimizer worker running, that

  * a stylesheet whose origin sends a header of its own has that header on
    every response, with many requests at the same time, also once the
    optimizer has had the time to build its copy;
  * a stylesheet without one is still served optimized.

Needs the lane fixture daemon_arm (PAGESPEED_DAEMON_LANE=1 or require).
"""

import os
import threading
import time
import uuid
from concurrent.futures import ThreadPoolExecutor
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from pagespeed_test_framework.client import PageSpeedClient

pytestmark = [
    pytest.mark.timeout(600),
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("daemon_arm"),
]

HOST = "daemon-purge.example.com"
HEADER = "X-Origin-Header"
OPTIMIZE_DEADLINE_S = 120.0
CLIENTS = 8
REQUESTS = 4000


def _css(marker: str) -> bytes:
    """A stylesheet the optimizer minifies onto one line; `marker` is in it."""
    rule = f".{marker} {{\n    color: #ff0000;\n    background: white;\n}}\n\n"
    return (f"/* {marker} */\n" + rule * 200).encode()


class _OriginHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def do_GET(self):  # noqa: N802 (http.server's name)
        # /origin-headers/<marker>/{plain,header}.css
        marker = self.path.split("/")[2]
        body = _css(marker)
        self.send_response(200)
        self.send_header("Content-Type", "text/css")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "public, max-age=600")
        if self.path.endswith("/header.css"):
            self.send_header(HEADER, "1")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class _Server(ThreadingHTTPServer):
    daemon_threads = True
    request_queue_size = 128


@pytest.fixture(scope="module", autouse=True)
def origin():
    port = os.environ.get("PAGESPEED_DAEMON_PURGE_ORIGIN_PORT", "")
    if not port.isdigit():
        pytest.fail("lane fixture daemon_arm is provided but "
                    "PAGESPEED_DAEMON_PURGE_ORIGIN_PORT is not set")
    server = _Server(("127.0.0.1", int(port)), _OriginHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield
    server.shutdown()
    server.server_close()


@pytest.fixture(scope="module")
def client(server_config) -> PageSpeedClient:
    return PageSpeedClient(server_config.host, server_config.port)


def _optimized(response) -> bool:
    return (response.status == 200 and response.header("Age") != ""
            and "\n" not in response.text.strip())


def test_the_origins_header_is_on_every_response(client):
    marker = f"m{uuid.uuid4().hex[:8]}"
    headers = {"Host": HOST}
    path = f"/origin-headers/{marker}/header.css"
    first = client.get(path, headers=headers)
    assert first.status == 200 and first.header(HEADER) == "1", first.headers
    # A stylesheet without the header, asked for after this one: once its
    # optimized copy is served, the optimizer is past this one too.
    client.fetch_until(f"/origin-headers/{marker}/plain.css", condition=_optimized,
                       timeout=OPTIMIZE_DEADLINE_S, headers=headers)

    def fetch(_):
        response = client.get(path, headers=headers)
        return (response.status, response.header(HEADER), response.header("Age"))

    started = time.time()
    with ThreadPoolExecutor(CLIENTS) as pool:
        answers = list(pool.map(fetch, range(REQUESTS)))
    wrong = [a for a in answers if a[:2] != (200, "1")]
    assert not wrong, (f"{len(wrong)} of {len(answers)} responses in "
                       f"{time.time() - started:.1f} s differ, first: {wrong[:3]}")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
