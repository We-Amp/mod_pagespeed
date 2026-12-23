#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The statistics tell a reload of nginx, a worker that died and a restart
apart.

Starts its own nginx on its own directory.
"""

import grp
import json
import os
import pwd
import re
import signal
import socket
import subprocess
import time
import urllib.error
import urllib.request

import pytest

WORKER = "nobody"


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
        self.pid_file = base / "nginx.pid"
        self.conf = base / "nginx.conf"
        self.master = None
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        user = ""
        if os.geteuid() == 0:
            group = grp.getgrgid(pwd.getpwnam(WORKER).pw_gid).gr_name
            user = f"user {WORKER} {group};"
        # The cache manager runs the start-up hook of a worker too.
        self.conf.write_text(
            f"""{load_module}
{user}
worker_processes 2;
pid {self.pid_file};
error_log {base}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  proxy_cache_path {base}/proxy_cache keys_zone=z:1m;
  fastcgi_temp_path {base}/fastcgi;
  uwsgi_temp_path {base}/uwsgi;
  scgi_temp_path {base}/scgi;
  pagespeed on;
  pagespeed FileCachePath {base}/cache;
  pagespeed FileCacheSizeKb 102400;
  pagespeed Statistics on;
  pagespeed GlobalAdminPath /pagespeed_global_admin;
  server {{
    listen 127.0.0.1:{self.port};
    server_name localhost;
  }}
}}
"""
        )

    def start(self):
        r = subprocess.run(
            [self.binary, "-p", str(self.base), "-e", "stderr", "-c", str(self.conf)],
            capture_output=True, text=True, timeout=120,
        )
        assert r.returncode == 0, r.stderr
        _wait_until(
            lambda: self.pid_file.exists() and self.pid_file.read_text().strip(),
            "nginx writes its pid file",
        )
        self.master = int(self.pid_file.read_text())

    def stop(self):
        if self.master is not None:
            # Our own master, by the pid file it wrote.
            os.kill(self.master, signal.SIGTERM)
            _wait_until(lambda: not _alive(self.master), "nginx stops")
            self.master = None

    def workers(self):
        out = subprocess.run(
            ["ps", "-eo", "pid=,ppid=,args="], capture_output=True, text=True, timeout=15
        ).stdout
        rows = [line.split(None, 2) for line in out.splitlines()]
        return {
            int(row[0]) for row in rows
            if int(row[1]) == self.master and "worker process" in row[2]
        }

    def stats(self):
        url = f"http://127.0.0.1:{self.port}/pagespeed_global_admin/stats_json"
        request = urllib.request.Request(url, headers={"Host": "localhost"})
        try:
            with urllib.request.urlopen(request, timeout=30) as response:
                return json.load(response)["variables"]
        except (urllib.error.URLError, OSError):
            return {}

    def wait_for(self, name, value):
        _wait_until(lambda: self.stats().get(name) == value, f"{name} is {value}")
        return self.stats()


@pytest.fixture
def nginx(tmp_path):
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
    base = tmp_path / "lifetime"
    base.mkdir()
    os.chmod(tmp_path, 0o755)
    os.chmod(base, 0o755)
    server = Nginx(base, binary, load_module)
    yield server
    server.stop()


def test_reload_dead_worker_and_restart(nginx):
    before_ms = int(time.time() * 1000)
    nginx.start()
    started = nginx.wait_for("child_start_count", 2)
    assert before_ms - 1000 <= started["server_start_ms"] <= time.time() * 1000
    assert started["server_reload_generation"] == 0

    # A worker that dies is replaced; nothing says the server restarted.
    victim = min(nginx.workers())
    os.kill(victim, signal.SIGKILL)
    after_kill = nginx.wait_for("child_start_count", 3)
    assert after_kill["child_shutdown_count"] == 0
    assert after_kill["server_start_ms"] == started["server_start_ms"]
    assert after_kill["process_start_ms"] == started["process_start_ms"]

    # A reload starts the counters over, not the server.
    old = nginx.workers()
    os.kill(nginx.master, signal.SIGHUP)
    _wait_until(lambda: not old & nginx.workers(), "the old workers exit")
    nginx.wait_for("server_reload_generation", 1)
    reloaded = nginx.wait_for("child_start_count", 2)
    assert reloaded["server_start_ms"] == started["server_start_ms"]
    assert reloaded["process_start_ms"] > started["process_start_ms"]

    nginx.stop()
    nginx.start()
    restarted = nginx.wait_for("child_start_count", 2)
    assert restarted["server_start_ms"] > started["server_start_ms"]
    assert restarted["server_reload_generation"] == 0


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
