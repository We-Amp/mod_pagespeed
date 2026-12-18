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

"""HTML cache breaker re-arm on a public admin: from the server itself only.

With PublicAdminAccess on, nginx accepts a re-arm request only when it can
only have been made on the server itself. A throwaway nginx on this host
serves the admin path; its address-replacing module trusts this host's
non-loopback address and reads a custom header.

- A client on this host's non-loopback address that names a loopback
  address in that header is refused.
- A loopback client that carries a header a proxy adds when it forwards a
  request is refused.
- A client on a Unix-socket listener is refused: it has no loopback peer.
- A plain loopback client is accepted.
"""

import http.client
import os
import pathlib
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import time
from typing import Dict, Tuple

import pytest

HOST = "rearm.example.test"
REARM_PATH = "/pagespeed_admin/html_cache_breaker?rearm=0:0"
CLIENT_HEADER = "X-Rearm-Test-Client"
REFUSED = "from the server itself only"


def _non_loopback_address() -> str:
    """This host's first non-127 IPv4 address."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("10.255.255.255", 1))  # no packet is sent
        address = probe.getsockname()[0]
    except OSError:
        address = ""
    finally:
        probe.close()
    if address and not address.startswith("127."):
        return address
    out = subprocess.run(["hostname", "-I"], capture_output=True, text=True)
    for candidate in out.stdout.split():
        if "." in candidate and not candidate.startswith("127."):
            return candidate
    pytest.skip("this host has no non-loopback IPv4 address")


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _stop_nginx(binary: str, args, pid_file: pathlib.Path) -> None:
    """Stops the throwaway nginx; signals only a verified master process."""
    subprocess.run([binary, "-s", "stop"] + args, capture_output=True,
                   timeout=30)
    deadline = time.time() + 10
    while pid_file.exists() and time.time() < deadline:
        time.sleep(0.1)
    try:
        pid = int(pid_file.read_text().strip())
    except (OSError, ValueError):
        return
    try:
        exe = os.path.realpath(f"/proc/{pid}/exe")
    except OSError:
        return
    if pid > 1 and exe == os.path.realpath(binary):
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            pass


@pytest.fixture
def public_admin_server():
    """A throwaway nginx with PublicAdminAccess on and the admin path."""
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    version = subprocess.run([binary, "-V"], capture_output=True, text=True)
    has_realip = "--with-http_realip_module" in version.stderr + version.stdout
    m = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    module_line = m.group(0) if m else ""
    own = _non_loopback_address()
    realip = (f"set_real_ip_from {own};\n    real_ip_header {CLIENT_HEADER};"
              if has_realip else "")
    # World-readable, for a worker that runs as another user.
    base = pathlib.Path(tempfile.mkdtemp(prefix="nginx-rearm-local-"))
    base.chmod(0o755)
    (base / "cache").mkdir()
    (base / "cache").chmod(0o777)
    port = _free_port()
    log = base / "error.log"
    (base / "nginx.conf").write_text(f"""{module_line}
worker_processes 1;
pid {base}/nginx.pid;
error_log {log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  pagespeed PublicAdminAccess on;
  pagespeed FileCachePath {base}/cache;
  server {{
    listen 127.0.0.1:{port};
    listen unix:{base}/admin.sock;
    server_name {HOST};
    pagespeed on;
    pagespeed AdminPath /pagespeed_admin;
    {realip}
  }}
}}
""")
    args = ["-p", str(base), "-e", str(log), "-c", str(base / "nginx.conf")]
    run = subprocess.run([binary] + args, capture_output=True, text=True,
                         timeout=60)
    assert run.returncode == 0, run.stderr
    try:
        deadline = time.time() + 30
        while True:
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", port)) == 0:
                    break
            assert time.time() < deadline, "nginx did not start"
            time.sleep(0.1)
        yield port, own, has_realip, log, base / "admin.sock"
    finally:
        _stop_nginx(binary, args, base / "nginx.pid")
        shutil.rmtree(base, ignore_errors=True)


def _rearm(port: int, source: str,
           extra: Dict[str, str] = None) -> Tuple[int, str]:
    headers = {"Host": HOST, "X-Requested-With": "XMLHttpRequest"}
    headers.update(extra or {})
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30,
                                      source_address=(source, 0))
    try:
        conn.request("POST", REARM_PATH, headers=headers)
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


class _UnixConnection(http.client.HTTPConnection):
    """HTTP over a Unix socket."""

    def __init__(self, path: str):
        super().__init__("localhost", timeout=30)
        self._path = path

    def connect(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(30)
        self.sock.connect(self._path)


@pytest.mark.nginx_only
@pytest.mark.requires_module
class TestRearmOnAPublicAdmin:
    """Re-arm from a remote client on a public admin is refused."""

    def test_remote_peer_named_loopback_by_a_header_is_refused(
            self, public_admin_server):
        port, own, has_realip, log, _ = public_admin_server
        if not has_realip:
            pytest.skip("this nginx is built without the realip module")
        status, body = _rearm(port, own, {CLIENT_HEADER: "127.0.0.1"})
        assert status == 403 and REFUSED in body, (
            f"HTTP {status}: {body[:300]!r} {log.read_text()[-2000:]}")

    def test_forwarded_request_from_loopback_is_refused(
            self, public_admin_server):
        port, _, _, log, _ = public_admin_server
        status, body = _rearm(port, "127.0.0.1",
                              {"X-Forwarded-For": "127.0.0.1"})
        assert status == 403 and REFUSED in body, (
            f"HTTP {status}: {body[:300]!r} {log.read_text()[-2000:]}")

    def test_unix_socket_request_is_refused(self, public_admin_server):
        _, _, _, log, sock = public_admin_server
        conn = _UnixConnection(str(sock))
        try:
            conn.request("POST", REARM_PATH, headers={
                "Host": HOST, "X-Requested-With": "XMLHttpRequest"})
            response = conn.getresponse()
            status = response.status
            body = response.read().decode("utf-8", "replace")
        finally:
            conn.close()
        assert status == 403 and REFUSED in body, (
            f"HTTP {status}: {body[:300]!r} {log.read_text()[-2000:]}")

    def test_plain_loopback_request_is_accepted(self, public_admin_server):
        port, _, _, log, _ = public_admin_server
        status, body = _rearm(port, "127.0.0.1")
        assert REFUSED not in body, (
            f"HTTP {status}: {body[:300]!r} {log.read_text()[-2000:]}")
        assert status != 403, f"HTTP {status}: {body[:300]!r}"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
