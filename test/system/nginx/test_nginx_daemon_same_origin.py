#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx daemon lane: requests that carry Origin, and the optimizer's cache.

The origin this file starts sends Access-Control-Allow-Origin and Vary: Origin
only to a request that carries Origin, so the copy stored from a request
without it has neither.

  * Another origin still gets the origin's own answer, with its headers.
  * The page's own origin gets the stored copy, with Vary: Origin, so a
    browser does not hand it to another origin of the same site. Over HTTP/2,
    where the host comes in :authority, too.
  * A request with more headers than the module keeps is not taken for one of
    the page's own origin.

Uses the default server of the listener PAGESPEED_DAEMON_PURGE_PORT, which
speaks HTTP/2 as well when this nginx can (PAGESPEED_DAEMON_PURGE_HTTP2=1).
Needs the lane fixture daemon_arm (PAGESPEED_DAEMON_LANE=1 or require).
"""

import os
import shutil
import socket
import subprocess
import threading
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from pagespeed_test_framework.client import PageSpeedClient

pytestmark = [
    pytest.mark.timeout(300),
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("daemon_arm"),
]

OPTIMIZE_DEADLINE_S = 120.0
CSS = b".same-origin-case {\n    color: #ff0000;\n}\n"


def _env_port(name: str) -> int:
    value = os.environ.get(name, "")
    if not value.isdigit():
        pytest.fail(f"lane fixture daemon_arm is provided but {name} is not set")
    return int(value)


class _OriginHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def do_GET(self):  # noqa: N802 (http.server's name)
        self.send_response(200)
        self.send_header("Content-Type", "text/css")
        self.send_header("Content-Length", str(len(CSS)))
        self.send_header("Cache-Control", "public, max-age=600")
        if self.headers.get("Origin"):
            self.send_header("Access-Control-Allow-Origin", self.headers["Origin"])
            self.send_header("Vary", "Origin")
        self.end_headers()
        self.wfile.write(CSS)

    def log_message(self, *args):
        pass


@pytest.fixture(scope="module", autouse=True)
def origin():
    server = ThreadingHTTPServer(
        ("127.0.0.1", _env_port("PAGESPEED_DAEMON_PURGE_ORIGIN_PORT")), _OriginHandler)
    server.daemon_threads = True
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield
    server.shutdown()
    server.server_close()


@pytest.fixture(scope="module")
def client(server_config) -> PageSpeedClient:
    return PageSpeedClient(server_config.host, _env_port("PAGESPEED_DAEMON_PURGE_PORT"))


@pytest.fixture(scope="module")
def stored(client):
    """(host, path, body) of a stylesheet the optimizer's copy is served of."""
    host = f"same-origin-{uuid.uuid4().hex[:8]}.example.test:{client.port}"
    path = f"/same-origin/{uuid.uuid4().hex[:12]}.css"
    response = client.fetch_until(
        path,
        condition=lambda r: r.header("Age") != "" and "\n" not in r.text.strip(),
        timeout=OPTIMIZE_DEADLINE_S,
        headers={"Host": host},
    )
    assert "origin" not in response.header("Vary").lower(), dict(response.headers)
    return host, path, response.text


def test_another_origin_gets_the_origins_own_headers(client, stored):
    host, path, _ = stored
    other = "https://other.example.test"
    for site in ("cross-site", "same-site", None):
        headers = {"Host": host, "Origin": other}
        if site:
            headers["Sec-Fetch-Site"] = site
        response = client.get(path, headers=headers)
        assert response.status == 200
        assert response.header("Age") == "", (site, dict(response.headers))
        assert response.header("Access-Control-Allow-Origin") == other, (
            site, dict(response.headers))


def test_the_pages_own_origin_gets_the_stored_copy(client, stored):
    host, path, body = stored
    response = client.get(path, headers={
        "Host": host, "Origin": f"http://{host}", "Sec-Fetch-Site": "same-origin"})
    assert response.status == 200
    assert response.header("Age") != "", dict(response.headers)
    assert response.text == body
    vary = [token.strip().lower() for token in response.header("Vary").split(",")]
    assert vary.count("origin") == 1, dict(response.headers)


def _curl_http2(client, stored, *headers):
    host, path, _ = stored
    curl = shutil.which("curl")
    if curl is None:
        pytest.skip("no curl")
    if os.environ.get("PAGESPEED_DAEMON_PURGE_HTTP2") != "1":
        pytest.skip("this nginx cannot speak HTTP/2 on a listener without TLS")
    version = subprocess.run([curl, "-V"], capture_output=True, text=True, timeout=30)
    if "HTTP2" not in version.stdout:
        pytest.skip("this curl has no HTTP/2")
    name = host.rsplit(":", 1)[0]
    command = [curl, "-sS", "--http2-prior-knowledge", "-D", "-", "-o", os.devnull,
               "--resolve", f"{name}:{client.port}:{socket.gethostbyname(client.host)}"]
    for header in headers:
        command += ["-H", header]
    result = subprocess.run(command + [f"http://{host}{path}"],
                            capture_output=True, text=True, timeout=60)
    assert result.returncode == 0, result.stderr
    lines = result.stdout.lower().splitlines()
    assert lines[0].startswith("http/2 200"), result.stdout
    return dict(line.split(": ", 1) for line in lines[1:] if ": " in line)


def test_over_http2(client, stored):
    host = stored[0]
    plain = _curl_http2(client, stored)
    assert "age" in plain and "origin" not in plain.get("vary", ""), plain
    same = _curl_http2(client, stored, f"Origin: http://{host}",
                       "Sec-Fetch-Site: same-origin")
    assert "age" in same and "origin" in same.get("vary", ""), same
    other = _curl_http2(client, stored, "Origin: http://other.example.test",
                        "Sec-Fetch-Site: cross-site")
    assert "age" not in other, other
    assert other.get("access-control-allow-origin") == "http://other.example.test"
    # Two lines, as an intermediary that adds its own would send.
    twice = _curl_http2(client, stored, f"Origin: http://{host}",
                        "Sec-Fetch-Site: same-origin", "Sec-Fetch-Site: cross-site")
    assert "age" not in twice, twice


def _raw_head(client, stored, padding):
    """The answer's head for a same-origin request with `padding` more lines."""
    host, path, _ = stored
    request = (f"GET {path} HTTP/1.1\r\nHost: {host}\r\nOrigin: http://{host}\r\n"
               "Sec-Fetch-Site: same-origin\r\nConnection: close\r\n"
               + "a: 1\r\n" * padding + "\r\n")
    with socket.create_connection((client.host, client.port), timeout=30) as sock:
        sock.sendall(request.encode())
        data = b""
        while b"\r\n\r\n" not in data:
            chunk = sock.recv(65536)
            if not chunk:
                break
            data += chunk
    return data.split(b"\r\n\r\n", 1)[0].decode().lower()


def test_a_request_with_dropped_headers_is_not_same_origin(client, stored):
    assert "\r\nage: " in _raw_head(client, stored, 10)
    # The module keeps 1000.  What the origin says to so many is its own.
    head = _raw_head(client, stored, 1100)
    assert head.startswith("http/1.1 "), head
    assert "\r\nage: " not in head, head


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
