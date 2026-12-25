#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""An origin's Cache-Control in more than one line.

Several lines mean the same as one line with their values joined by commas
(RFC 9110, 5.3), whatever the spelling of the name. Every directive the origin
states has to reach the client, whichever line it is on.

The host strip-off.example.com (lane fixture strip_echo) reaches the origin
this module starts in two ways: /cut_off/ with MapProxyDomain, where the module
fetches and answers, and /strip_echo/ with the server's own proxying.
"""

import collections
import itertools
import os
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler
from typing import List, NamedTuple
from urllib.parse import urlsplit

import pytest

from pagespeed_test_framework.closing_origin import ClosingOrigin

pytestmark = pytest.mark.requires_fixture("strip_echo")

HOST = "strip-off.example.com"
MAPPED = "/cut_off"
PROXIED = "/strip_echo"

BODIES = {
    "css": ("text/css", b".a { color: #ff0000; }\n"),
    "txt": ("text/plain", b"plain\n"),
    "html": ("text/html", b"<!doctype html><html><head><title>t</title></head>"
                          b"<body><p>t</p></body></html>\n"),
}

NAMES = {"usual": "Cache-Control", "lower": "cache-control"}
LINES = {
    "private-first": ["private", "max-age=600"],
    "private-last": ["max-age=600", "private"],
    "no-store-first": ["no-store", "max-age=600"],
    "no-store-last": ["max-age=600", "no-store"],
    "three-lines": ["private", "no-transform", "max-age=600"],
    "one-line": ["private, max-age=600"],
    "one-line-shared": ["max-age=600"],
    "no-transform-first": ["no-transform", "max-age=600"],
    "no-transform-last": ["max-age=600", "no-transform"],
}
LIMITED = [case for case in LINES if {"private", "no-store"} & set(
    value.strip() for line in LINES[case] for value in line.split(","))]

_SEEN: collections.Counter = collections.Counter()
_IDS = itertools.count(1)


class _Origin(BaseHTTPRequestHandler):
    """.../<spelling>/<case>/<file>.<kind>"""

    protocol_version = "HTTP/1.1"

    def do_GET(self):  # noqa: N802 (http.server naming)
        spelling, case, name = urlsplit(self.path).path.split("/")[-3:]
        _SEEN[name] += 1
        content_type, body = BODIES[name.rsplit(".", 1)[1]]
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        for value in LINES[case]:
            self.send_header(NAMES[spelling], value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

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
    status: int
    lines: List[str]  # the values of the Cache-Control lines, in order

    @property
    def directives(self) -> List[str]:
        return sorted(value.strip() for line in self.lines
                      for value in line.split(",") if value.strip())


def _name(kind: str) -> str:
    return f"f{next(_IDS)}-{time.monotonic_ns()}.{kind}"


def _get(route: str, spelling: str, case: str, name: str) -> _Answer:
    port = int(os.environ["PAGESPEED_STRIP_TAGS_PORT"])
    data = b""
    with socket.create_connection(("localhost", port), timeout=30) as conn:
        conn.sendall((f"GET {route}/{spelling}/{case}/{name} HTTP/1.1\r\n"
                      f"Host: {HOST}:{port}\r\nConnection: close\r\n"
                      "Accept-Encoding: identity\r\n\r\n").encode("latin-1"))
        for chunk in iter(lambda: conn.recv(65536), b""):
            data += chunk
    head = data.split(b"\r\n\r\n", 1)[0].decode("latin-1").split("\r\n")
    fields = [line.partition(":") for line in head[1:]]
    answer = _Answer(int(head[0].split(" ", 2)[1]),
                     [value.strip() for field, _, value in fields
                      if field.lower() == "cache-control"])
    print(f"{route} {spelling} {case} {name.rsplit('.', 1)[1]}: {answer}")
    return answer


def _stated(case: str) -> List[str]:
    return _Answer(200, LINES[case]).directives


@pytest.mark.parametrize("spelling", NAMES)
@pytest.mark.parametrize("case", LINES)
@pytest.mark.parametrize("kind", ["css", "txt"])
def test_a_mapped_file_keeps_every_directive_once(kind, case, spelling):
    answer = _get(MAPPED, spelling, case, _name(kind))
    assert answer.status == 200
    # The module may add its own s-maxage (InPlaceSMaxAgeSec) to a file that
    # shared caches may keep.
    directives = [directive for directive in answer.directives
                  if case in LIMITED or not directive.startswith("s-maxage=")]
    assert directives == _stated(case), answer.lines


@pytest.mark.parametrize("spelling", NAMES)
@pytest.mark.parametrize("case", LIMITED)
@pytest.mark.parametrize("kind", ["css", "txt"])
@pytest.mark.parametrize("route", [MAPPED, PROXIED])
def test_a_limited_file_is_asked_for_each_time(route, kind, case, spelling):
    name = _name(kind)
    for requests in range(1, 4):
        assert _get(route, spelling, case, name).status == 200
        assert _SEEN[name] == requests
        time.sleep(0.2)


@pytest.mark.parametrize("spelling", NAMES)
@pytest.mark.parametrize("case", LIMITED)
def test_a_file_the_server_proxies_keeps_its_limits(case, spelling):
    answer = _get(PROXIED, spelling, case, _name("css"))
    limits = {"private", "no-store"} & set(_stated(case))
    assert limits <= set(answer.directives), answer.lines


@pytest.mark.parametrize("spelling", NAMES)
@pytest.mark.parametrize("case", LIMITED)
def test_a_page_the_server_proxies_keeps_its_limits(case, spelling):
    answer = _get(PROXIED, spelling, case, _name("html"))
    assert answer.status == 200
    limits = {"private", "no-store"} & set(_stated(case))
    assert limits <= set(answer.directives), answer.lines


@pytest.mark.parametrize("spelling", NAMES)
@pytest.mark.parametrize("case", ["no-transform-first", "no-transform-last"])
def test_a_file_kept_in_place_keeps_every_directive(case, spelling):
    name = _name("css")
    deadline = time.monotonic() + 15
    while True:
        before = _SEEN[name]
        answer = _get(PROXIED, spelling, case, name)
        if before and _SEEN[name] == before:
            break  # answered from the cache
        assert time.monotonic() < deadline, "the file was never kept"
        time.sleep(0.2)
    names = {directive.split("=")[0] for directive in answer.directives}
    assert {"max-age", "no-transform"} <= names, answer.lines


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
