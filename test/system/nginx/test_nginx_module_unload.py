#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx keeps running when a reload adds or removes the module.

The module redirects the setters of nginx's own gzip directives while it reads
a configuration. After a reload without ``load_module`` those directives are
nginx's alone again: they must not touch what the module noted for an earlier
configuration, which is freed memory by then.

Each case starts its own nginx, with the harness's binary and module, and
reloads it. MALLOC_PERTURB_ makes glibc overwrite freed memory, so a use of it
shows on every run and not by chance.
"""

import http.client
import os
import re
import signal
import socket
import subprocess
import time

import pytest

CSS = ".rule { color: #123456; margin: 0px 0px 0px 0px; }\n" * 200
RUNS = 8
GZIP_LINE = pytest.mark.parametrize("gzip", ["gzip on;", ""], ids=["gzip_on", "no_gzip_line"])


class _Nginx:
    def __init__(self, root):
        self.root = root
        self.process = None
        self.generation = 0
        self.binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
        harness_conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
        if not self.binary or not os.path.exists(harness_conf):
            pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
        with open(harness_conf) as f:
            load = re.search(r"^\s*load_module\s+[^;]+;", f.read(), re.M)
        if load is None:
            pytest.skip("the module is not loaded")
        self.load_module = load.group(0)
        (root / "www").mkdir()
        (root / "www" / "s.css").write_text(CSS)
        (root / "cache").mkdir()
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]

    def write(self, module, http=""):
        self.generation += 1
        user = "user root;" if os.geteuid() == 0 else ""
        (self.root / "nginx.conf").write_text(f"""{self.load_module if module else ""}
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
  types {{ text/css css; }}
  {f"pagespeed FileCachePath {self.root}/cache;" if module else ""}
  {http}
  server {{
    listen 127.0.0.1:{self.port};
    root {self.root}/www;
    {"pagespeed on; pagespeed InPlaceResourceOptimization off;" if module else ""}
    add_header X-Generation {self.generation};
  }}
}}
""")

    def css(self):
        """The stylesheet's (configuration, coding)."""
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            connection.request("GET", "/s.css", headers={"Accept-Encoding": "gzip"})
            response = connection.getresponse()
            response.read()
            return response.getheader("X-Generation"), response.getheader("Content-Encoding")
        finally:
            connection.close()

    @property
    def css_coding(self):
        """The coding under the configuration written last.  Just after a
        reload the outgoing worker still answers some connections; the
        master must live all the time."""
        deadline = time.time() + 30
        seen = None
        while time.time() < deadline:
            assert self.process.poll() is None, (
                f"nginx's master process ended with status {self.process.returncode}")
            try:
                seen = self.css()
                if seen[0] == str(self.generation):
                    return seen[1]
            except (OSError, http.client.HTTPException):
                pass
            time.sleep(0.05)
        log = (self.root / "error.log").read_text()[-2000:]
        pytest.fail(f"configuration {self.generation} not in use, but {seen}: {log}")

    def start(self, **conf):
        self.write(**conf)
        self.process = subprocess.Popen(
            [self.binary, "-p", str(self.root), "-e", "stderr", "-c",
             str(self.root / "nginx.conf"), "-g", "daemon off;"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            env={**os.environ, "MALLOC_PERTURB_": "165"})
        assert self.css_coding in (None, "gzip")

    def reload(self, **conf):
        self.write(**conf)
        self.process.send_signal(signal.SIGHUP)
        assert self.css_coding in (None, "gzip")

    def failed_reload(self, **conf):
        """A configuration nginx refuses at its end; the old one stays."""
        self.write(**conf)
        with open(self.root / "nginx.conf", "a") as f:
            f.write("no_such_directive;\n")
        refused = (self.root / "error.log").read_text().count("no_such_directive")
        self.process.send_signal(signal.SIGHUP)
        self.generation -= 1
        deadline = time.time() + 30
        while (self.root / "error.log").read_text().count("no_such_directive") <= refused:
            assert self.process.poll() is None, "nginx's master process ended"
            assert time.time() < deadline, "the reload was not tried"
            time.sleep(0.05)
        assert self.css_coding in (None, "gzip")

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()


@pytest.fixture
def nginx(tmp_path):
    server = _Nginx(tmp_path)
    yield server
    server.stop()


@pytest.mark.nginx_only
class TestModuleUnload:
    @pytest.mark.parametrize("run", range(RUNS))
    @GZIP_LINE
    def test_reload_without_the_module(self, nginx, gzip, run):
        nginx.start(module=True, http=gzip)
        assert nginx.css_coding == "gzip"
        nginx.reload(module=False, http=gzip)
        assert nginx.css_coding is None
        nginx.reload(module=False, http="gzip on; gzip_types text/css;")
        assert nginx.css_coding == "gzip"
        nginx.reload(module=False, http="gzip on; gzip_vary on; gzip_proxied any;"
                                        " gzip_http_version 1.0;")
        assert nginx.css_coding is None

    @pytest.mark.parametrize("run", range(RUNS))
    @GZIP_LINE
    def test_gzip_types_in_the_first_reload_without_the_module(self, nginx, gzip, run):
        nginx.start(module=True, http=gzip)
        for _ in range(2):
            nginx.reload(module=False, http="gzip on; gzip_types text/css;")
            assert nginx.css_coding == "gzip"

    @GZIP_LINE
    def test_reload_adds_the_module(self, nginx, gzip):
        nginx.start(module=False, http=gzip)
        assert nginx.css_coding is None
        for _ in range(3):
            nginx.reload(module=True, http=gzip)
            assert nginx.css_coding == "gzip"
            nginx.reload(module=False, http=gzip)
            assert nginx.css_coding is None
            nginx.reload(module=False, http="gzip on; gzip_types text/xml;")
            assert nginx.css_coding is None

    @GZIP_LINE
    def test_reloads_with_the_module_present(self, nginx, gzip):
        nginx.start(module=True, http=gzip)
        for _ in range(2):
            nginx.reload(module=True, http=gzip)
            assert nginx.css_coding == "gzip"
        nginx.reload(module=True, http="gzip on; gzip_types text/xml;")
        assert nginx.css_coding is None
        nginx.reload(module=True, http=gzip)
        assert nginx.css_coding == "gzip"

    @GZIP_LINE
    def test_module_removed_after_a_failed_reload(self, nginx, gzip):
        nginx.start(module=True, http=gzip)
        nginx.failed_reload(module=True, http=gzip)
        assert nginx.css_coding == "gzip"
        # Refused as well, and the configuration in use must not change.
        nginx.failed_reload(module=False, http="gzip on; gzip_types text/xml;")
        assert nginx.css_coding == "gzip"
        for _ in range(2):
            nginx.reload(module=False, http="gzip on; gzip_types text/css;")
            assert nginx.css_coding == "gzip"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
