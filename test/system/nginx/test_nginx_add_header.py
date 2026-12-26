#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""add_header and files served in place from the optimizer worker's cache.

A header that nginx's configuration adds is added again to an answer from the
cache, so it must not keep a file from being optimized in place. A header the
origin itself sent cannot be put back, so such a file stays on the ordinary
path, whatever the configuration adds next to it.

The module's own nginx runs in front of files on disk, an HTTP origin and a
FastCGI origin, with the lane's optimizer worker.
"""

import http.client
import os
import re
import signal
import socket
import socketserver
import struct
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from nginx.reload import running_workers, wait_until_gone

pytestmark = [
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("daemon_arm"),
    pytest.mark.timeout(180),
]

CSS = b".rule { color: #123456; margin: 0px 0px 0px 0px; }\n" * 200
CSP = "default-src 'self'"
# What the origin sends for /<name>/s.css, next to the type and a lifetime.
ORIGIN = {
    "plain": {},
    "site": {"X-Site": "origin"},
    "csp": {"Content-Security-Policy": CSP},
    "cors": {"Access-Control-Allow-Origin": "https://a.test"},
    "private": {"Cache-Control": "private, max-age=600"},
    # try_files falls back to a named location, which keeps the URL.
    "named": {},
}
HSTS = 'add_header Strict-Transport-Security "max-age=1000" always;'
STS = "Strict-Transport-Security"

# location: (directives, origin name; None is a file on disk; "fastcgi" is the
# FastCGI origin, "fastcgi-own" one that sends X-Own itself)
OPTIMIZED = {
    "hsts-file": (f"expires 1h; {HSTS}", None),
    "hsts-proxy": (HSTS, "plain"),
    "hsts-fastcgi": (HSTS, "fastcgi"),
    "not-always": ('expires 1h; add_header Strict-Transport-Security "max-age=1000";', None),
}
# location: (directives, origin name, header, its values on every answer)
ORDINARY = {
    "same-name": (f"{HSTS} add_header X-Site config;", "site",
                  "X-Site", ["origin", "config"]),
    "same-name-hidden": ("proxy_hide_header X-Site; add_header X-Site config;", "site",
                         "X-Site", ["config"]),
    "other-letter-case": (f"{HSTS} add_header x-SITE config;", "site",
                          "X-Site", ["origin", "config"]),
    "fastcgi-origin": (HSTS, "fastcgi-own", "X-Own", ["origin"]),
    "proxy-cache": (f"{HSTS} proxy_cache lane; add_header X-Cache $upstream_cache_status;",
                    "csp", "Content-Security-Policy", [CSP]),
    "origin-csp": (HSTS, "csp", "Content-Security-Policy", [CSP]),
    "origin-cors": (HSTS, "cors", "Access-Control-Allow-Origin", ["https://a.test"]),
    "hidden-same-name": (
        "proxy_hide_header Content-Security-Policy;"
        " add_header Content-Security-Policy $upstream_http_content_security_policy;",
        "csp", "Content-Security-Policy", [CSP]),
    "hidden-other-name": (
        "proxy_hide_header X-Site; add_header X-Copy $upstream_http_x_site;",
        "site", "X-Copy", ["origin"]),
    "origin-private": ('add_header Cache-Control "public";', "private",
                       "Cache-Control", ["private, max-age=600", "public"]),
    "config-private": ('add_header Cache-Control "private";', "plain",
                       "Cache-Control", ["max-age=600", "private"]),
    "set-cookie": ("expires 1h; add_header Set-Cookie who=$http_x_who;", None,
                   "Set-Cookie", ["who=ann"]),
    "vary-origin": (f"expires 1h; {HSTS} add_header Vary Origin;", None, STS,
                    ["max-age=1000"]),
}
OTHER = {
    "control": ("expires 1h;", None),
    "variable": ("expires 1h; add_header X-Who $http_x_who;"
                 " add_header X-Id $request_id;", None),
    "cors-star": ('expires 1h; add_header Access-Control-Allow-Origin "*";', None),
    "cache-control": ('add_header Cache-Control "public, max-age=600";', None),
    "vary-encoding": ("expires 1h; add_header Vary Accept-Encoding;", None),
}


class _HttpOrigin(BaseHTTPRequestHandler):
    def do_GET(self):
        headers = {"Content-Type": "text/css", "Content-Length": str(len(CSS)),
                   "Cache-Control": "max-age=600", "ETag": '"o1"'}
        headers.update(ORIGIN[self.path.split("/")[1]])
        self.send_response(200)
        for name, value in headers.items():
            self.send_header(name, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(CSS)

    do_HEAD = do_GET

    def log_message(self, *args):
        pass


class _FastCgiOrigin(socketserver.StreamRequestHandler):
    """Answers every request with the stylesheet."""

    extra = b""

    def handle(self):
        while True:
            head = self.rfile.read(8)
            if len(head) < 8:
                return
            _, kind, request_id, length, padding = struct.unpack("!BBHHBx", head)
            self.rfile.read(length + padding)
            if kind == 5 and length == 0:  # the end of the request body
                break
        answer = (b"Status: 200 OK\r\nContent-Type: text/css\r\n"
                  b"Cache-Control: max-age=600\r\n" + self.extra + b"\r\n" + CSS)

        def record(kind, data):
            return struct.pack("!BBHHBx", 1, kind, request_id, len(data), 0) + data

        self.wfile.write(record(6, answer) + record(6, b"") + record(3, bytes(8)))


class _FastCgiOriginWithHeader(_FastCgiOrigin):
    extra = b"X-Own: origin\r\n"


class _Tcp(socketserver.ThreadingTCPServer):
    daemon_threads = True


@pytest.fixture(scope="module")
def origins():
    servers = (ThreadingHTTPServer(("127.0.0.1", 0), _HttpOrigin),
               _Tcp(("127.0.0.1", 0), _FastCgiOrigin),
               _Tcp(("127.0.0.1", 0), _FastCgiOriginWithHeader))
    for server in servers:
        threading.Thread(target=server.serve_forever, daemon=True).start()
    yield [server.server_address[1] for server in servers]
    for server in servers:
        server.shutdown()
        server.server_close()


class _Nginx:
    def __init__(self, root, origins, host):
        self.root, self.host = root, host
        self.http, *fastcgi = origins
        self.fastcgi = dict(zip(("fastcgi", "fastcgi-own"), fastcgi))
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.process = None
        self.binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
        conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
        if not self.binary or not os.path.exists(conf):
            pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
        with open(conf) as f:
            harness = f.read()
        self.load_module = re.search(r"^\s*load_module\s+[^;]+;", harness, re.M).group(0)
        self.worker = re.search(
            r"pagespeed DaemonSocketPath [^;]+;\s*pagespeed DaemonVolumePath [^;]+;",
            harness).group(0)
        (root / "cache").mkdir()

    def file(self, directory):
        path = self.root / "www" / directory / "s.css"
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(CSS)
        os.utime(path, (1700000000, 1700000000))

    def location(self, name, directives, origin):
        if origin is None:
            self.file(name)
            source = f"root {self.root}/www;"
        elif origin in self.fastcgi:
            source = (f"fastcgi_pass 127.0.0.1:{self.fastcgi[origin]};"
                      " fastcgi_param REQUEST_METHOD $request_method;")
        else:
            source = f"proxy_pass http://127.0.0.1:{self.http}/{origin}/;"
        return f"location /{name}/ {{ {directives} {source} }}\n"

    def write(self, locations):
        user = "user root;" if os.geteuid() == 0 else ""
        (self.root / "nginx.conf").write_text(f"""{self.load_module}
{user}
worker_processes 1;
pid {self.root}/nginx.pid;
error_log {self.root}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {self.root}/t1; proxy_temp_path {self.root}/t2;
  fastcgi_temp_path {self.root}/t3; uwsgi_temp_path {self.root}/t4;
  scgi_temp_path {self.root}/t5;
  proxy_cache_path {self.root}/proxy keys_zone=lane:1m;
  types {{ text/css css; }}
  pagespeed FileCachePath {self.root}/cache;
  server {{
    listen 127.0.0.1:{self.port};
    server_name {self.host};
    pagespeed on;
    {self.worker}
    {locations}
  }}
}}
""")

    def start(self):
        self.process = subprocess.Popen(
            [self.binary, "-p", str(self.root), "-e", "stderr", "-c",
             str(self.root / "nginx.conf"), "-g", "daemon off;"],
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        deadline = time.time() + 30
        while time.time() < deadline:
            if self.process.poll() is not None:
                pytest.fail(f"nginx did not start: {self.process.stderr.read()}")
            try:
                socket.create_connection(("127.0.0.1", self.port), 1).close()
                return
            except OSError:
                time.sleep(0.1)
        pytest.fail("nginx did not listen in time")

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()

    def fetch(self, name, method="GET", **headers):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        connection.request(method, f"/{name}/s.css", headers={"Host": self.host, **headers})
        response = connection.getresponse()
        response.body = response.read()
        connection.close()
        return response

    def optimized(self, name, **headers):
        """The first optimized answer from the worker's cache."""
        deadline = time.time() + 20
        while time.time() < deadline:
            response = self.fetch(name, **headers)
            assert response.status == 200
            if _is_optimized(response):
                return response
            time.sleep(0.5)
        pytest.fail(f"/{name}/ is not optimized in place: {response.getheaders()}")


def _is_optimized(response):
    return len(response.body) < len(CSS) and response.getheader("Age") is not None


def _values(response, name):
    return [v for k, v in response.getheaders() if k.lower() == name.lower()]


@pytest.fixture(scope="module")
def nginx(tmp_path_factory, origins):
    server = _Nginx(tmp_path_factory.mktemp("addheader"), origins, "add-header.test")
    cases = {**OPTIMIZED, **OTHER, **{k: v[:2] for k, v in ORDINARY.items()}}
    text = "".join(server.location(k, *v) for k, v in cases.items())
    for directory in ("outer", "outer/own", "outer/inherits"):
        server.file(directory)
    text += f"""
    location /outer/ {{
      root {server.root}/www; expires 1h; add_header X-Place outer;
      location /outer/own/ {{ add_header X-Place own; }}
      location /outer/inherits/ {{ expires 2h; }}
    }}
    location /named/ {{ root {server.root}/nothing; try_files $uri @app; }}
    location @app {{ {HSTS} proxy_pass http://127.0.0.1:{server.http}; }}"""
    server.write(text)
    server.start()
    yield server
    server.stop()


class TestAddedHeaderDoesNotBlock:
    @pytest.mark.parametrize("name", OPTIMIZED)
    def test_once_on_every_kind_of_answer(self, nginx, name):
        full = nginx.optimized(name)
        assert _values(full, STS) == ["max-age=1000"]
        for status, method, headers in (
                (206, "GET", {"Range": "bytes=0-9"}),
                (304, "GET", {"If-None-Match": full.getheader("ETag")}),
                (200, "HEAD", {})):
            response = nginx.fetch(name, method, **headers)
            assert response.status == status, method
            # Age: from the worker's cache, not from the ordinary path.
            assert response.getheader("Age") is not None, (status, method)
            assert _values(response, STS) == ["max-age=1000"], (status, method)
            assert response.body == (full.body[:10] if status == 206 else b"")

    def test_variables_are_those_of_the_request(self, nginx):
        ann = nginx.optimized("variable", **{"X-Who": "ann"})
        bob = nginx.fetch("variable", **{"X-Who": "bob"})
        nobody = nginx.fetch("variable")
        assert _is_optimized(bob) and _is_optimized(nobody)
        assert [_values(r, "X-Who") for r in (ann, bob, nobody)] == [["ann"], ["bob"], []]
        ids = [v for r in (ann, bob, nobody) for v in _values(r, "X-Id")]
        assert len(ids) == len(set(ids)) == 3

    def test_cors_header_of_the_configuration(self, nginx):
        response = nginx.optimized("cors-star")
        assert _values(response, "Access-Control-Allow-Origin") == ["*"]
        cross = nginx.fetch("cors-star", Origin="https://b.test")
        assert _values(cross, "Access-Control-Allow-Origin") == ["*"]

    @pytest.mark.parametrize("name, value", [
        ("outer", "outer"), ("outer/own", "own"), ("outer/inherits", "outer")])
    def test_value_of_the_nested_location(self, nginx, name, value):
        assert _values(nginx.optimized(name), "X-Place") == [value]

    def test_one_cache_control_line(self, nginx):
        lines = _values(nginx.optimized("cache-control"), "Cache-Control")
        assert len(lines) == 1, lines
        directives = [d.strip() for d in lines[0].split(",")]
        assert directives.count("public") == 1
        assert [d for d in directives if d.startswith("max-age")] == ["max-age=600"]

    def test_one_vary_line(self, nginx):
        assert _values(nginx.optimized("vary-encoding"), "Vary") == ["Accept-Encoding"]

    def test_new_value_after_a_reload(self, tmp_path, origins):
        server = _Nginx(tmp_path, origins, "add-header-reload.test")
        try:
            directives, origin = OPTIMIZED["hsts-file"]
            server.write(server.location("f", directives, origin))
            server.start()
            assert _values(server.optimized("f"), STS) == ["max-age=1000"]
            old = running_workers(tmp_path / "error.log")
            server.write(server.location("f", directives.replace("1000", "2000"), origin))
            server.process.send_signal(signal.SIGHUP)
            wait_until_gone(tmp_path / "error.log", old)
            assert _values(server.optimized("f"), STS) == ["max-age=2000"]
        finally:
            server.stop()


class TestOrdinaryPath:
    @pytest.mark.parametrize("name", ORDINARY)
    def test_not_from_the_cache_and_complete(self, nginx, name):
        """Asked more often, and for longer, than the control file needs."""
        _, _, header, expected = ORDINARY[name]
        nginx.optimized("control")
        for _ in range(12):
            response = nginx.fetch(name, **{"X-Who": "ann"})
            assert response.status == 200
            assert _values(response, header) == expected
            assert response.getheader("Age") is None
            assert response.body == CSS
            time.sleep(0.5)
        if name == "proxy-cache":
            assert response.getheader("X-Cache") == "HIT"

    def test_the_log_names_the_header_once(self, nginx):
        """Two locations have the origin's policy, one line reports it."""
        def lines():
            log = (nginx.root / "error.log").read_text(errors="replace")
            return [line for line in log.splitlines()
                    if "cannot reproduce its response header" in line]

        deadline = time.time() + 20
        while not any("Content-Security-Policy" in line for line in lines()):
            assert time.time() < deadline, lines()
            nginx.fetch("origin-csp")
            nginx.fetch("proxy-cache")
            time.sleep(0.5)
        policy = [line for line in lines() if "Content-Security-Policy" in line]
        assert len(policy) == 1, policy
        assert "/s.css" in policy[0] and "comes from the origin" in policy[0]
        assert not any(STS in line for line in lines())

    def test_named_location_of_try_files(self, nginx):
        """Never from the cache: the first location does not have the header."""
        nginx.optimized("control")
        for _ in range(12):
            response = nginx.fetch("named")
            assert (response.status, response.body) == (200, CSS)
            assert _values(response, STS) == ["max-age=1000"]
            assert response.getheader("Age") is None
            time.sleep(0.5)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
