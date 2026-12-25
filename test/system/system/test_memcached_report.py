#!/usr/bin/env python3
# Copyright (c) 2026 We-Amp B.V.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""With MemcachedServers, a server stores what a page's script reports and goes
on serving. A throwaway nginx or Apache with one server process uses a small
memcached server that lives in this file, so nothing else has to run.
"""

import glob
import http.client
import os
import pathlib
import re
import shutil
import socket
import socketserver
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse
import zlib

import pytest

pytestmark = [pytest.mark.not_iis, pytest.mark.not_envoy, pytest.mark.requires_module]

BROWSER = {
    "Accept": "text/html,*/*;q=0.8",
    "User-Agent": (
        "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
        "(KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36"
    ),
}
REPORT_ARGUMENTS = re.compile(
    r"CriticalImages\.Run\('([^']*)','([^']*)','([^']*)',\w+,\w+,'([^']*)'\)"
)

GET, SET, DELETE, NO_OP, GET_QUIETLY = 0x00, 0x01, 0x04, 0x0A, 0x0D
GET_WITH_KEY = 0x0C


class _MemcachedHandler(socketserver.StreamRequestHandler):
    """The operations of memcached's binary protocol that the module uses."""

    def _reply(self, opcode, opaque, status=0, key=b"", value=b"", extras=b""):
        body = extras + key + value
        self.wfile.write(
            struct.pack(">BBHBBHI4s8x", 0x81, opcode, len(key), len(extras), 0,
                        status, len(body), opaque) + body
        )

    def handle(self):
        values = self.server.values
        while True:
            header = self.rfile.read(24)
            if len(header) < 24:
                return
            _, opcode, key_size, extras_size, _, _, body_size, opaque = struct.unpack(
                ">BBHBBHI4s8x", header
            )
            body = self.rfile.read(body_size)
            key = body[extras_size:extras_size + key_size]
            if opcode in (GET, GET_WITH_KEY, GET_QUIETLY):
                value = values.get(key)
                shown = b"" if opcode == GET else key
                if value is not None:
                    self._reply(opcode, opaque, key=shown, value=value, extras=bytes(4))
                elif opcode != GET_QUIETLY:
                    self._reply(opcode, opaque, status=1)
            elif opcode == SET:
                values[key] = body[extras_size + key_size:]
                self._reply(opcode, opaque)
            elif opcode == DELETE:
                self._reply(opcode, opaque, status=0 if values.pop(key, None) else 1)
            elif opcode == NO_OP:
                self._reply(opcode, opaque)
            else:
                self._reply(opcode, opaque, status=0x81)


class _Memcached(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), _MemcachedHandler)
        self.values = {}


def _png() -> bytes:
    """Noise of 100 by 100 pixels: too large to become part of the page."""
    rows = b"".join(b"\0" + os.urandom(300) for _ in range(100))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(
            ">I", zlib.crc32(kind + data)
        )

    header = struct.pack(">IIBBBBB", 100, 100, 8, 2, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _nginx(base: pathlib.Path, port: int, memcached_port: int):
    """Writes the configuration; returns the commands that start and stop."""
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    lane_conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(lane_conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    module = re.search(r"^\s*load_module\s+[^;]+;", open(lane_conf).read(), re.M)
    (base / "nginx.conf").write_text(f"""{module.group(0) if module else ""}
worker_processes 1;
pid {base}/nginx.pid;
error_log {base}/error.log info;
events {{ worker_connections 64; }}
http {{
  types {{ text/html html; image/png png; }}
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  pagespeed FileCachePath {base}/cache;
  server {{
    listen 127.0.0.1:{port};
    server_name 127.0.0.1;
    root {base}/www;
    pagespeed on;
    pagespeed MemcachedServers 127.0.0.1:{memcached_port};
    location ~ "^/ngx_pagespeed_beacon$" {{ }}
  }}
}}
""")
    start = [binary, "-p", str(base), "-e", str(base / "error.log"),
             "-c", str(base / "nginx.conf")]
    return start, start + ["-s", "stop"]


def _apache(base: pathlib.Path, port: int, memcached_port: int):
    """Writes the configuration; returns the commands that start and stop."""
    binary = shutil.which("apache2") or "/usr/sbin/apache2"
    modules = sorted(glob.glob("/etc/apache2/mods-enabled/*.load"))
    if not os.path.exists(binary) or not any("pagespeed" in m for m in modules):
        pytest.skip("needs Debian's layout of the Apache modules")
    user = "User www-data\nGroup www-data" if os.geteuid() == 0 else ""
    includes = "\n".join(f"Include {m}" for m in modules)
    (base / "apache.conf").write_text(f"""ServerRoot {base}
{includes}
{user}
ServerName 127.0.0.1
Listen 127.0.0.1:{port}
PidFile {base}/apache.pid
DefaultRuntimeDir {base}
ErrorLog {base}/error.log
DocumentRoot {base}/www
<IfModule mpm_prefork_module>
  StartServers 1
  ServerLimit 1
</IfModule>
<IfModule !mpm_prefork_module>
  StartServers 1
  ServerLimit 1
  ThreadsPerChild 8
  MaxRequestWorkers 8
</IfModule>
<IfModule mime_module>
  TypesConfig /etc/mime.types
</IfModule>
ModPagespeed on
AddOutputFilterByType MOD_PAGESPEED_OUTPUT_FILTER text/html
ModPagespeedFileCachePath {base}/cache
ModPagespeedMemcachedServers 127.0.0.1:{memcached_port}
<Directory {base}/www>
  Require all granted
</Directory>
""")
    command = [binary, "-f", str(base / "apache.conf"), "-k"]
    return command + ["start"], command + ["stop"]


@pytest.fixture
def server(server_config):
    """The port of the throwaway server, its memcached, and its log."""
    # World-readable, for a server process that runs as another user.
    base = pathlib.Path(tempfile.mkdtemp(prefix="memcached-report-"))
    base.chmod(0o755)
    (base / "cache").mkdir()
    (base / "cache").chmod(0o777)
    (base / "www").mkdir()
    for i in range(8):
        (base / "www" / f"{i}.png").write_bytes(_png())
    (base / "www" / "index.html").write_text(
        "<html><head><title>t</title></head><body>"
        + "".join(f"<img src={i}.png>" for i in range(8)) + "</body></html>"
    )
    port = _free_port()
    with _Memcached() as memcached:
        threading.Thread(target=memcached.serve_forever, daemon=True).start()
        configure = _nginx if server_config.is_nginx else _apache
        log = base / "error.log"
        try:
            start, stop = configure(base, port, memcached.server_address[1])
            # To a file: the server would keep a pipe open.
            with open(base / "start.txt", "w") as out:
                code = subprocess.run(start, stdout=out, stderr=out, timeout=60).returncode
            assert code == 0, (base / "start.txt").read_text()
            try:
                deadline = time.time() + 30
                while True:
                    with socket.socket() as s:
                        if s.connect_ex(("127.0.0.1", port)) == 0:
                            break
                    assert time.time() < deadline, "the server did not start"
                    time.sleep(0.1)
                yield port, memcached, log
            finally:
                subprocess.run(stop, capture_output=True, timeout=60)
                pid_file = base / ("nginx.pid" if server_config.is_nginx else "apache.pid")
                deadline = time.time() + 10
                while pid_file.exists() and time.time() < deadline:
                    time.sleep(0.1)
        finally:
            memcached.shutdown()
            shutil.rmtree(base, ignore_errors=True)


def _request(port: int, method: str, path: str, body: str = None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=15)
    headers = dict(BROWSER)
    if body is not None:
        headers["Content-Type"] = "application/x-www-form-urlencoded"
    try:
        conn.request(method, path, body=body, headers=headers)
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


def test_server_goes_on_after_a_report(server):
    port, memcached, log = server
    arguments = None
    deadline = time.time() + 30
    while arguments is None and time.time() < deadline:
        status, page = _request(port, "GET", "/index.html")
        assert status == 200, page
        arguments = REPORT_ARGUMENTS.search(page)
        time.sleep(0.2)
    assert arguments, f"the page asks for no report: {page}"
    # Otherwise this test would pass without using memcached.
    assert memcached.values, log.read_text()[-2000:]

    path, url, options_hash, nonce = arguments.groups()
    try:
        status, _ = _request(
            port, "POST",
            f"{urllib.parse.urlsplit(path).path}?url={urllib.parse.quote(url, safe='')}",
            f"oh={options_hash}&n={nonce}&ci=123456",
        )
    except socket.timeout:
        pytest.fail("the server does not answer the report")
    assert status == 204
    for _ in range(3):
        status, _ = _request(port, "GET", "/index.html")
        assert status == 200


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
