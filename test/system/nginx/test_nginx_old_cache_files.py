#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""Old cache files are removed when nginx starts, and only then.

`nginx -t` removes nothing. A start removes files of another cache format,
also when they belong to root and the workers do not. A reload that changes
the size of the cache keeps the file that the old workers still use, and a
later start removes it.

Starts its own nginx on its own directory.
"""

import grp
import os
import pwd
import re
import shutil
import signal
import socket
import subprocess
import time

import pytest

WORKER = "nobody"
REMOVED = "Removed old cache file "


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
    def __init__(self, base, binary, load_module, backend_port):
        self.base = base
        self.binary = binary
        self.load_module = load_module
        self.backend_port = backend_port
        self.cache = base / "cache"
        self.conf = base / "nginx.conf"
        self.pid_file = base / "nginx.pid"
        self.log = base / "error.log"
        self.master = None
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]

    def configure(self, size_kb):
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
  pagespeed FileCachePath {self.cache};
  pagespeed FileCacheSizeKb {size_kb};
  pagespeed FileCacheSmallTierPercent 0;
  server {{
    listen 127.0.0.1:{self.port};
    location / {{ return 200; }}
    location /hold {{
      pagespeed off;
      proxy_pass http://127.0.0.1:{self.backend_port};
    }}
  }}
}}
"""
        )

    def run(self, *args):
        r = subprocess.run(
            [
                self.binary, "-p", str(self.base), "-e", "stderr",
                "-c", str(self.conf), *args,
            ],
            capture_output=True,
            text=True,
            timeout=120,
        )
        assert r.returncode == 0, r.stderr

    def start(self):
        self.run()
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
            ["ps", "-eo", "pid=,ppid="], capture_output=True, text=True, timeout=15
        ).stdout
        rows = [tuple(map(int, line.split())) for line in out.splitlines()]
        return {pid for pid, ppid in rows if ppid == self.master}

    def volumes(self):
        return {p.name for p in self.cache.glob("cyclone-*.dat")}

    def removed(self, name):
        return f"{REMOVED}{self.cache}/{name} " in self.log.read_text(
            errors="replace"
        )

    def make_old(self, name):
        """The file looks as if it was written more than 24 hours ago."""
        then = time.time() - 25 * 3600
        os.utime(self.cache / name, (then, then))


@pytest.fixture
def backend():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        listener.listen(1)
        listener.settimeout(30)
        yield listener


@pytest.fixture
def nginx(tmp_path, backend):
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
    base = tmp_path / "old_files"
    base.mkdir()
    os.chmod(tmp_path, 0o755)
    os.chmod(base, 0o755)
    server = Nginx(base, binary, load_module, backend.getsockname()[1])
    yield server
    server.stop()


def test_start_removes_files_of_another_format(nginx):
    nginx.configure(100 * 1024)
    nginx.start()
    nginx.stop()
    (current,) = nginx.volumes()
    other = re.sub(r"^cyclone-\d+-", "cyclone-9-", current)
    assert other != current
    # Copied by this user: root's, when the test runs as root.
    shutil.copyfile(nginx.cache / current, nginx.cache / other)
    (nginx.cache / "cache.flush").touch()

    nginx.run("-t")
    assert nginx.volumes() == {current, other}

    nginx.start()
    assert nginx.volumes() == {current}
    assert nginx.removed(other)
    assert not nginx.removed(current)
    assert (nginx.cache / "cache.flush").exists()


def test_reload_keeps_the_file_of_old_workers(nginx, backend):
    nginx.configure(100 * 1024)
    nginx.start()
    (old,) = nginx.volumes()
    _wait_until(lambda: len(nginx.workers()) == 1, "the worker starts")
    (old_worker,) = nginx.workers()

    # A request without an answer yet keeps the old worker alive.
    with socket.create_connection(("127.0.0.1", nginx.port), timeout=30) as client:
        client.sendall(b"GET /hold HTTP/1.0\r\nHost: localhost\r\n\r\n")
        upstream, _ = backend.accept()
        with upstream:
            nginx.configure(108 * 1024)
            nginx.make_old(old)
            os.kill(nginx.master, signal.SIGHUP)
            _wait_until(
                lambda: nginx.workers() - {old_worker}, "the reload starts a worker"
            )
            assert old_worker in nginx.workers()
            assert old in nginx.volumes()
            assert len(nginx.volumes()) == 2
            assert not nginx.removed(old)
    _wait_until(lambda: not _alive(old_worker), "the old worker exits")

    nginx.stop()
    nginx.make_old(old)
    nginx.start()
    assert old not in nginx.volumes()
    assert len(nginx.volumes()) == 1
    assert nginx.removed(old)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
