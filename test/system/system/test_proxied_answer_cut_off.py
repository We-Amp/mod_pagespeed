#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""MapProxyDomain: a file the origin does not send to its end.

The host strip-off.example.com (lane fixture strip_echo) maps /cut_off/ to the
origin this module starts, with MapProxyDomain. That origin sends a file in
full, stops after a few bytes or halfway, or takes longer than
FetcherTimeOutMs (5 s by default) over it. A visitor gets the whole file or an
error, never part of the file as if it were all of it, and never a connection
that stays open without the rest.
"""

import os
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler
from typing import Dict, NamedTuple, Optional
from urllib.parse import urlsplit

import pytest

from pagespeed_test_framework.closing_origin import ClosingOrigin

pytestmark = pytest.mark.requires_fixture("strip_echo")

HOST = "strip-off.example.com"
BODY = b"".join(b"%07d\n" % i for i in range(32 * 1024))  # 256 KiB
# The slow file takes PIECES * PAUSE_S, well over the 5 s a fetch may take.
PIECES = 10
PAUSE_S = 1.0
# How long a client waits for the next byte before it calls the server stuck.
SILENCE_S = 20.0


class _Origin(BaseHTTPRequestHandler):
    """/cut_off/<whole|begun|broken|slow>/<length|chunked>/<name>"""

    protocol_version = "HTTP/1.1"

    def do_GET(self):  # noqa: N802 (http.server naming)
        _, _, how, framing, _ = urlsplit(self.path).path.split("/")
        chunked = framing == "chunked"
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Cache-Control", "max-age=600")
        if chunked:
            self.send_header("Transfer-Encoding", "chunked")
        else:
            self.send_header("Content-Length", str(len(BODY)))
        self.end_headers()
        size = len(BODY) // PIECES + 1
        pieces = [BODY[i:i + size] for i in range(0, len(BODY), size)]
        if how == "broken":
            pieces = pieces[:PIECES // 2]
        elif how == "begun":
            pieces = [BODY[:100]]
        try:
            for piece in pieces:
                if chunked:
                    piece = b"%x\r\n%s\r\n" % (len(piece), piece)
                self.wfile.write(piece)
                self.wfile.flush()
                if how == "slow":
                    time.sleep(PAUSE_S)
            if how in ("begun", "broken"):
                time.sleep(0.2)  # what was sent arrives before the end does
                self.close_connection = True
            elif chunked:
                self.wfile.write(b"0\r\n\r\n")
        except OSError:  # the server gave up on this file
            self.close_connection = True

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


class _Answer(NamedTuple):
    status: Optional[int]  # None: the connection was closed without an answer
    headers: Dict[str, str]
    body: bytes
    whole: bool  # the answer ended the way its headers said it would


def _get(path: str, version: str = "1.1") -> _Answer:
    """GET; reads to the end of the answer, or until the server closes the
    connection."""
    port = int(os.environ["PAGESPEED_STRIP_TAGS_PORT"])
    with socket.create_connection(("localhost", port), timeout=SILENCE_S) as conn:
        conn.sendall((f"GET {path} HTTP/{version}\r\nHost: {HOST}:{port}\r\n"
                      "Accept-Encoding: identity\r\n\r\n").encode("latin-1"))
        with conn.makefile("rb") as stream:
            try:
                return _read_answer(stream)
            except socket.timeout:
                pytest.fail(f"{path}: the server neither sent the rest nor "
                            f"closed the connection in {SILENCE_S:.0f} s")


def _read_answer(stream) -> _Answer:
    status_line = stream.readline()
    if not status_line:
        return _Answer(None, {}, b"", False)
    status = int(status_line.split(b" ", 2)[1])
    headers: Dict[str, str] = {}
    for line in iter(stream.readline, b"\r\n"):
        name, _, value = line.decode("latin-1").partition(":")
        headers[name.strip().lower()] = value.strip()
    body, whole = b"", False
    try:
        if "content-length" in headers:
            length = int(headers["content-length"])
            while len(body) < length:
                data = stream.read1(min(65536, length - len(body)))
                if not data:
                    break
                body += data
            whole = len(body) == length
        elif "transfer-encoding" not in headers:
            # Ends with the connection: whole, for all the client can tell.
            body, whole = stream.read(), True
        else:
            assert headers["transfer-encoding"] == "chunked", headers
            while True:
                line = stream.readline()
                if not line.endswith(b"\r\n"):
                    break
                size = int(line, 16)
                data = stream.read(size + 2)
                body += data[:size]
                if len(data) < size + 2:
                    break
                if size == 0:
                    whole = True
                    break
    except ConnectionResetError:
        pass
    return _Answer(status, headers, body, whole)


def _cut_short_reports(path: str) -> int:
    """How often nginx's error log says the origin did not send all of path."""
    with open(os.environ["PAGESPEED_NGINX_ERROR_LOG"], errors="replace") as log:
        return log.read().count(
            f'the origin did not send the whole response for "{path}"')


@pytest.mark.parametrize("framing", ["length", "chunked"])
def test_a_whole_file_is_passed_on(framing):
    answer = _get(f"/cut_off/whole/{framing}/file.bin")
    assert answer.status == 200, answer.headers
    assert answer.whole
    assert answer.body == BODY


@pytest.mark.parametrize("framing", ["length", "chunked"])
@pytest.mark.parametrize("how", ["begun", "broken", "slow"])
def test_a_file_cut_short_is_an_error_for_the_visitor(how, framing, server_config):
    path = f"/cut_off/{how}/{framing}/file.bin"
    reports = _cut_short_reports(path) if server_config.is_nginx else 0
    answer = _get(path)
    assert answer.body != BODY, "the origin was meant to stop early"
    assert answer.status is not None, "the connection was closed without an answer"
    if answer.status == 200:
        # nginx had the headers before the origin failed: what it has goes out,
        # and the connection ends before the answer does. Also for "begun",
        # which is less than nginx collects before it sends (postpone_output).
        assert not answer.whole, (
            f"{len(answer.body)} of {len(BODY)} bytes passed on as the whole file")
        assert BODY.startswith(answer.body)
        assert server_config.is_nginx, "Apache still had the headers in hand"
        assert _cut_short_reports(path) == reports + 1, "closed for another reason"
    else:
        assert answer.status == 502, answer.headers
        assert answer.whole
        assert BODY[:64] not in answer.body
        assert "max-age=600" not in answer.headers.get("cache-control", "")


@pytest.mark.nginx_only  # Apache answers with an error page
def test_a_client_that_cannot_see_the_cut_gets_no_part_of_the_file():
    """HTTP/1.0 has no chunks: for a file of unknown length the end of the
    connection is the end of the file."""
    answer = _get("/cut_off/begun/chunked/file.bin", version="1.0")
    assert not (answer.status == 200 and answer.whole), answer


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
