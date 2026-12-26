#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx: the Web Bot Auth counter follows its file over a reload.

The counter file lives in the folder of FileCachePath. A reload that names
another FileCachePath must count the requests of the new workers in the file
there, and no longer in the file of the old folder.

Starts its own nginx on its own directory, as the user that runs the test, and
as root with another worker user when that is root. The counts are read from
the two files themselves.
"""

import grp
import http.client
import os
import pathlib
import pwd
import re
import shutil
import signal
import socket
import struct
import subprocess
import tempfile
import time

import pytest

from nginx.reload import running_workers
from system.test_webbotauth import VERIFIED, signed_headers

WORKER = "nobody"
HOST = "webbotauth-reload.example.com"
COUNTER_FILE = ".pagespeed-webbotauth-counter"
# The public halves of the keys system/test_webbotauth.py signs with.
KEYS = ('{"keys":[{"kty":"OKP","crv":"Ed25519","kid":"test-key-1",'
        '"x":"11qYAYKxCrfVS_7TyWQHOg7hcvPapiMlrwIaaPcHURo"}]}')


def _wait_until(condition, what, timeout=60.0):
    deadline = time.monotonic() + timeout
    while not condition():
        assert time.monotonic() < deadline, f"timed out: {what}"
        time.sleep(0.1)


def _alive(pid):
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        pass
    return True


class Nginx:
    def __init__(self, base, binary, load_module):
        self.base = base
        self.binary = binary
        self.load_module = load_module
        self.conf = base / "nginx.conf"
        self.pid_file = base / "nginx.pid"
        self.log = base / "error.log"
        self.master = None
        (base / "www").mkdir()
        (base / "www" / "page.html").write_text(
            "<html><head><title>w</title></head><body>probe</body></html>\n")
        (base / "keys.json").write_text(KEYS + "\n")
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]

    def configure(self, name):
        """Writes the configuration with the cache folder `name`, and returns
        the counter file that belongs to it."""
        cache = self.base / name / "cache"
        user = ""
        if os.geteuid() == 0:
            worker = pwd.getpwnam(WORKER)
            user = f"user {WORKER} {grp.getgrgid(worker.pw_gid).gr_name};"
        base = self.base
        self.conf.write_text(
            f"""{self.load_module}
{user}
worker_processes 1;
pid {self.pid_file};
error_log {self.log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  fastcgi_temp_path {base}/fastcgi;
  uwsgi_temp_path {base}/uwsgi;
  scgi_temp_path {base}/scgi;
  pagespeed on;
  pagespeed RewriteLevel PassThrough;
  pagespeed FileCachePath {cache};
  server {{
    listen 127.0.0.1:{self.port};
    server_name {HOST};
    root {base}/www;
    add_header X-Verified-Bot $x_verified_bot always;
    pagespeed WebBotAuth on;
    pagespeed WebBotAuthKeyDirectoryFile "{base}/keys.json";
    pagespeed WebBotAuthVerifiedBots "test-key-1=testbot";
    pagespeed WebBotAuthPublicCounter public;
  }}
}}
"""
        )
        return cache / COUNTER_FILE

    def start(self):
        # The counter file's place comes from FileCachePath alone.
        env = {name: value for name, value in os.environ.items()
               if not name.startswith("PAGESPEED_WEB_BOT_AUTH_COUNTER_")}
        r = subprocess.run(
            [self.binary, "-p", str(self.base), "-e", "stderr", "-c", str(self.conf)],
            capture_output=True, text=True, timeout=120, env=env,
        )
        assert r.returncode == 0, r.stderr
        _wait_until(
            lambda: self.pid_file.exists() and self.pid_file.read_text().strip(),
            "nginx writes its pid file",
        )
        self.master = int(self.pid_file.read_text())
        _wait_until(lambda: running_workers(self.log), "a worker starts")

    def stop(self):
        if self.master is not None:
            # Our own master, by the pid file it wrote.
            os.kill(self.master, signal.SIGTERM)
            _wait_until(lambda: not _alive(self.master), "nginx stops")
            self.master = None

    def reload(self):
        """Reads the configuration again, and returns when the workers from
        before are gone, so that a worker of the new configuration answers."""
        old = running_workers(self.log)
        assert old, "no worker processes before the reload"
        os.kill(self.master, signal.SIGHUP)
        _wait_until(
            lambda: running_workers(self.log) and not old & running_workers(self.log),
            "the reload replaces the workers",
        )

    def signed_request(self):
        """One request with a signature the key file verifies: counted once."""
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=30)
        try:
            headers = {"Host": HOST, "User-Agent": "TestBot/1.0"}
            headers.update(signed_headers(HOST))
            conn.request("GET", f"/page.html?wba={time.time()}", headers=headers)
            response = conn.getresponse()
            response.read()
            assert response.status == 200, response.status
            assert response.getheader("X-Verified-Bot") == VERIFIED
        finally:
            conn.close()


def _verified(counter_file) -> int:
    """The count of verified requests in a counter file: the 64-bit number
    after the two 32-bit ones the file starts with (its mark and version)."""
    return struct.unpack_from("<Q", counter_file.read_bytes(), 8)[0]


@pytest.fixture
def nginx():
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    if os.geteuid() == 0:
        try:
            pwd.getpwnam(WORKER)
        except KeyError:
            pytest.skip(f"no {WORKER} user")
    load_module = "\n".join(
        re.findall(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    )
    # Not tmp_path: another user, such as the workers', cannot enter that.
    base = pathlib.Path(tempfile.mkdtemp(prefix="pagespeed_wba_counter_reload_"))
    os.chmod(base, 0o755)
    server = Nginx(base, binary, load_module)
    yield server
    server.stop()
    shutil.rmtree(base, ignore_errors=True)


@pytest.mark.nginx_only
def test_a_reload_with_another_cache_path_counts_in_the_new_file(nginx):
    first = nginx.configure("one")
    nginx.start()
    nginx.signed_request()
    assert _verified(first) == 1

    second = nginx.configure("two")
    assert second != first and not second.exists()
    nginx.reload()
    nginx.signed_request()
    assert second.exists(), "no counter file in the new cache folder"
    assert (_verified(first), _verified(second)) == (1, 1)

    # And it stays that way: the old file gets nothing more.
    nginx.signed_request()
    assert (_verified(first), _verified(second)) == (1, 2)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
