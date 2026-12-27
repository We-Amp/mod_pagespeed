#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A public console tells the optimizer that its reader is a public one.

With PublicAdminAccess on, a throwaway nginx, or a virtual host of its own in
the Apache under test, reads from a stand-in for the optimizer, which keeps the headers of each request it gets and answers with
the header's value. A reader from the server itself gets the full answer; a
reader from this host's other address, or one a proxy passed on, is public.
The reader's own header of that name changes nothing. The module's own message
history hides the values in the addresses it names from the public reader.
"""

import http.client
import http.server
import json
import os
import pathlib
import re
import shutil
import socket
import socketserver
import subprocess
import tempfile
import threading
import time

import pytest

from pagespeed_test_framework.ports import reserve_port
from system.test_admin_rearm_local import _non_loopback_address, _stop_nginx
from system.test_console_statistics import _reload_apache, _require_apache_control, _sudo

HEADER = "X-PageSpeed-Public-Reader"
URLS = "/pagespeed_global_admin/v1/daemon/cache/urls"
# No such host: the module names the address in a message.
ADDRESS = "http://user:value1@config.example.test/c?id=value2"
MESSAGES = "/pagespeed_global_admin/message_history"

APACHE_CONF = """Listen 0.0.0.0:{port}
ModPagespeedPublicAdminAccess on
<VirtualHost *:{port}>
  ModPagespeedRemoteConfigurationUrl "{address}"
  ServerName reader.example.test
  DocumentRoot "/var/www/html"
  ModPagespeedDaemonApiSocketPath {base}/api.sock
  <Location /pagespeed_global_admin>
    Require all granted
    SetHandler pagespeed_global_admin
  </Location>
</VirtualHost>
"""


class _Optimizer(socketserver.ThreadingMixIn, socketserver.UnixStreamServer):
    daemon_threads = True

    def __init__(self, path):
        self.seen = []
        super().__init__(path, _OptimizerHandler)


class _OptimizerHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        markers = self.headers.get_all(HEADER, [])
        self.server.seen.append(markers)
        refused = bool(markers) and self.path.startswith("/v1/logs")
        body = json.dumps({"urls": [], "markers": markers}).encode()
        self.send_response(401 if refused else 200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def address_string(self):
        return "unix"

    def log_message(self, *args):
        pass


@pytest.fixture(params=["on", "off"])
def public_console(request):
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    own = _non_loopback_address()
    module = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    base = pathlib.Path(tempfile.mkdtemp(prefix="nginx-public-reader-"))
    base.chmod(0o755)
    (base / "cache").mkdir()
    (base / "cache").chmod(0o777)
    port = reserve_port()
    log = base / "error.log"
    optimizer = _Optimizer(str(base / "api.sock"))
    os.chmod(base / "api.sock", 0o777)
    threading.Thread(target=optimizer.serve_forever, daemon=True).start()
    (base / "nginx.conf").write_text(f"""{module.group(0) if module else ""}
worker_processes 1;
pid {base}/nginx.pid;
error_log {log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  pagespeed PublicAdminAccess {request.param};
  pagespeed MessageBufferSize 100000;
  pagespeed FileCachePath {base}/cache;
  pagespeed GlobalAdminPath /pagespeed_global_admin;
  server {{
    listen 0.0.0.0:{port};
    server_name reader.example.test;
    pagespeed on;
    pagespeed DaemonApiSocketPath {base}/api.sock;
    pagespeed RemoteConfigurationUrl "{ADDRESS}";
  }}
}}
""")
    args = ["-p", str(base), "-e", str(log), "-c", str(base / "nginx.conf")]
    try:
        run = subprocess.run([binary] + args, capture_output=True, text=True, timeout=60)
        assert run.returncode == 0, run.stderr
        deadline = time.time() + 30
        while True:
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", port)) == 0:
                    break
            assert time.time() < deadline, "nginx did not start"
            time.sleep(0.1)
        yield request.param == "on", port, own, optimizer
    finally:
        _stop_nginx(binary, args, base / "nginx.pid")
        optimizer.shutdown()
        optimizer.server_close()
        shutil.rmtree(base, ignore_errors=True)


def _get(address, port, path, headers=None):
    conn = http.client.HTTPConnection(address, port, timeout=30)
    try:
        conn.request("GET", path, headers={"Host": "reader.example.test", **(headers or {})})
        response = conn.getresponse()
        return response.status, json.loads(response.read())
    finally:
        conn.close()


def _check(is_public, port, own, optimizer):
    outside = ["1"] if is_public else []
    proxied = {"X-Forwarded-For": "127.0.0.1"}
    for address, headers, expected in [
        ("127.0.0.1", {}, []),
        ("127.0.0.1", {HEADER: "1"}, []),
        (own, {}, outside),
        (own, {HEADER: "0"}, outside),
        (own, {HEADER: ""}, outside),
        (own, {"Connection": HEADER, HEADER: "0"}, outside),
        ("127.0.0.1", proxied, outside),
        ("127.0.0.1", {**proxied, HEADER: "0"}, outside),
    ]:
        status, body = _get(address, port, URLS, headers)
        assert status == 200, body
        assert body["markers"] == expected, (address, headers)
        assert optimizer.seen[-1] == expected

    logs = "/pagespeed_global_admin/v1/daemon/logs"
    assert _get("127.0.0.1", port, logs)[0] == 200
    status, body = _get(own, port, logs)
    if is_public:
        assert (status, body) == (403, {"error": "hidden_from_public_reader"})
    else:
        assert status == 200


def _check_messages(is_public, port, own):
    deadline = time.time() + 60
    while True:
        status, body = _get("127.0.0.1", port, MESSAGES)
        assert status == 200, body
        if any(ADDRESS in m["message"] for m in body["messages"]):
            break
        assert time.time() < deadline, body
        time.sleep(0.5)
    assert "query_values_hidden" not in body
    for query in ("", "?grouped=1"):
        status, body = _get(own, port, MESSAGES + query)
        assert status == 200, body
        assert body.get("query_values_hidden", False) is is_public
        text = json.dumps(body)
        if is_public:
            assert "value1" not in text and "value2" not in text
    status, body = _get(own, port, MESSAGES)
    shown = "http://***@config.example.test/c?id=***" if is_public else ADDRESS
    assert any(shown in m["message"] for m in body["messages"]), body


@pytest.mark.nginx_only
@pytest.mark.requires_module
def test_the_optimizer_is_told_of_a_public_reader(public_console):
    is_public, port, own, _ = public_console
    _check(*public_console)
    _check_messages(is_public, port, own)


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.requires_stats
def test_the_optimizer_is_told_of_a_public_reader_on_apache(client, server_config):
    _require_apache_control()
    sites = "/etc/apache2/sites-enabled"
    if not os.path.isdir(sites):
        pytest.skip(f"needs {sites}")
    own = _non_loopback_address()
    conf = f"{sites}/zz-console-public-reader-test.conf"
    base = pathlib.Path(tempfile.mkdtemp(prefix="apache-public-reader-"))
    base.chmod(0o755)
    port = reserve_port()
    optimizer = _Optimizer(str(base / "api.sock"))
    os.chmod(base / "api.sock", 0o777)
    threading.Thread(target=optimizer.serve_forever, daemon=True).start()
    try:
        _sudo("tee", conf, input=APACHE_CONF.format(port=port, base=base, address=ADDRESS))
        _reload_apache(client, server_config)
        _check(True, port, own, optimizer)
        _check_messages(True, port, own)
    finally:
        _sudo("rm", "-f", conf)
        _reload_apache(client, server_config)
        optimizer.shutdown()
        optimizer.server_close()
        shutil.rmtree(base, ignore_errors=True)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
