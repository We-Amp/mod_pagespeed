#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""The cache and log folders are writable by the server's user only.

nginx runs without a umask, so the module sets every mode itself, at a start
and at a reload. What others could write is not used: a cache file is replaced
and a statistics log starts again. A server whose folders were never open
keeps its cache. `nginx -t` changes nothing.

Starts its own nginx on its own directory, as the user that runs the test, and
as root with another worker user when that is root.
"""

import grp
import http.server
import os
import pathlib
import pwd
import re
import shutil
import signal
import socket
import stat
import subprocess
import tempfile
import threading
import time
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


def _mode(path):
    return stat.S_IMODE(os.lstat(path).st_mode)


class Origin(http.server.BaseHTTPRequestHandler):
    """Answers with the marker that is current when the request arrives."""

    def do_GET(self):
        self.server.requests += 1
        body = f".{self.server.marker} {{ color: red }}\n".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/css")
        self.send_header("Cache-Control", "public, max-age=3600")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


class Nginx:
    def __init__(self, base, binary, load_module, origin):
        self.base = base
        self.binary = binary
        self.load_module = load_module
        self.origin = origin
        self.conf = base / "nginx.conf"
        self.pid_file = base / "nginx.pid"
        self.log = base / "error.log"
        self.master = None
        self.url = "/a.css"
        # Not reached by a test that compares the log's beginning, also on a
        # slow machine: a log at its limit loses its oldest records.
        self.log_limit_kb = 10240
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.configure("one")

    def configure(self, name):
        self.cache = self.base / name / "cache"
        self.logs = self.base / f"{name}_logs" / "pagespeed"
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
  pagespeed InPlaceResourceOptimization on;
  pagespeed FileCachePath {self.cache};
  pagespeed FileCacheSizeKb 102400;
  pagespeed LogDir {self.logs};
  pagespeed Statistics on;
  pagespeed StatisticsLogging on;
  pagespeed StatisticsLoggingIntervalMs 100;
  pagespeed StatisticsLoggingMaxFileSizeKb {self.log_limit_kb};
  server {{
    listen 127.0.0.1:{self.port};
    location / {{ proxy_pass http://127.0.0.1:{self.origin.server_port}; }}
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

    def reload(self):
        _wait_until(lambda: len(self.workers()) == 1, "one worker runs")
        (old,) = self.workers()
        os.kill(self.master, signal.SIGHUP)
        _wait_until(
            lambda: self.workers() and old not in self.workers(),
            "the reload replaces the worker",
        )

    def fetch(self):
        url = f"http://127.0.0.1:{self.port}{self.url}"
        with urllib.request.urlopen(url, timeout=30) as response:
            return response.read().decode()

    def cache_entry(self, marker):
        """Leaves an answer of the origin in the cache, and changes the origin."""
        self.url = f"/{marker}.css"
        self.origin.marker = marker

        def answered_without_origin():
            # The module may also fetch the file itself, a little later.
            before = self.origin.requests
            for _ in range(5):
                assert marker in self.fetch()
                time.sleep(0.2)
            return self.origin.requests == before

        _wait_until(answered_without_origin, "the cache answers")
        self.origin.marker = "later"
        assert marker in self.fetch()

    def wait_for_log(self):
        """The log is written while requests are served."""
        log = self.logs / "stats_log_global"
        _wait_until(lambda: self.fetch() and log.exists(), "the log is written")
        return log

    def volumes(self):
        return list(self.cache.glob("cyclone*"))

    def warnings(self):
        return re.findall(
            r"Every user of this machine.*", self.log.read_text(errors="replace")
        )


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
    base = pathlib.Path(tempfile.mkdtemp(prefix="pagespeed_file_modes_"))
    os.chmod(base, 0o755)
    origin = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Origin)
    origin.marker = "first"
    origin.requests = 0
    threading.Thread(target=origin.serve_forever, daemon=True).start()
    server = Nginx(base, binary, load_module, origin)
    yield server
    server.stop()
    origin.shutdown()
    shutil.rmtree(base, ignore_errors=True)


def _give_away(path):
    """Makes another user the owner, which only root can do."""
    owner = "daemon"
    if os.geteuid() == 0:
        shutil.chown(path, owner)
        return
    try:
        subprocess.run(
            ["sudo", "-n", "chown", owner, str(path)],
            check=True, capture_output=True, timeout=15,
        )
    except (OSError, subprocess.CalledProcessError):
        pytest.skip("needs root or sudo to give a file away")


def _open_to_others(nginx):
    paths = []
    for top in (nginx.cache.parent, nginx.logs.parent):
        paths.append(top)
        paths.extend(top.rglob("*"))
    return [str(p) for p in paths if _mode(p) & 0o002]


def test_modes_after_start_and_reload(nginx):
    nginx.start()
    nginx.wait_for_log()
    assert nginx.volumes()
    assert _open_to_others(nginx) == []

    # The master itself makes these folders and files.
    nginx.configure("two")
    nginx.reload()
    nginx.wait_for_log()
    assert nginx.volumes()
    assert _open_to_others(nginx) == []
    assert nginx.warnings() == []


def test_folders_that_were_not_open_keep_their_contents(nginx):
    nginx.start()
    nginx.cache_entry("kept")
    log = nginx.wait_for_log()
    first_line = log.read_text().splitlines()[0]
    for again in (nginx.reload, lambda: (nginx.stop(), nginx.start())):
        again()
        assert "kept" in nginx.fetch()
        assert log.read_text().splitlines()[0] == first_line
    assert nginx.warnings() == []


@pytest.mark.parametrize("what", ["file", "folder"])
def test_nothing_from_an_open_cache_is_served(nginx, what):
    nginx.start()
    nginx.cache_entry("stale")
    changed = nginx.volumes() if what == "file" else [nginx.cache]
    for path in changed:
        os.chmod(path, 0o777 if path.is_dir() else 0o666)

    nginx.run("-t")
    assert all(_mode(path) & 0o002 for path in changed)
    assert "stale" in nginx.fetch()

    nginx.reload()
    assert "later" in nginx.fetch()
    assert _open_to_others(nginx) == []
    assert len(nginx.warnings()) == (1 if what == "folder" else 0)

    # Once: what is cached from here on stays.
    nginx.cache_entry("fresh")
    nginx.reload()
    assert "fresh" in nginx.fetch()
    assert len(nginx.warnings()) == (1 if what == "folder" else 0)


def test_a_cache_file_of_another_user_is_replaced(nginx):
    nginx.start()
    nginx.cache_entry("stale")
    for path in nginx.volumes():
        _give_away(path)
    nginx.reload()
    assert "later" in nginx.fetch()
    owner = nginx.cache.stat().st_uid
    assert [path.stat().st_uid for path in nginx.volumes()] == [owner] * len(
        nginx.volumes()
    )


def test_what_others_left_in_an_open_log_folder_is_not_used(nginx):
    nginx.start()
    log = nginx.wait_for_log()
    nginx.stop()
    log.write_text("timestamp: 1\nnot_ours: 1\n")
    _give_away(log)
    for name in ("packs", "daemon-html"):
        (nginx.logs / name).mkdir()
        (nginx.logs / name / "left").write_text("x")
    os.chmod(nginx.logs, 0o777)
    nginx.start()
    nginx.wait_for_log()
    assert "not_ours" not in log.read_text()
    assert log.stat().st_uid == nginx.logs.stat().st_uid
    for name in ("packs", "daemon-html"):
        assert not (nginx.logs / name / "left").exists()
        assert len(list(nginx.logs.glob(f"{name}.untrusted-*/left"))) == 1


def test_statistics_log(nginx):
    nginx.log_limit_kb = 64
    nginx.configure("one")
    nginx.start()
    log = nginx.wait_for_log()

    # Writable by others: starts again.
    nginx.stop()
    log.write_text("timestamp: 1\nnot_ours: 1\n")
    os.chmod(log, 0o666)
    nginx.start()
    nginx.wait_for_log()
    assert "not_ours" not in log.read_text()

    # Goes on after it was cut to size, and stays closed.
    first = log.read_text().splitlines()[0]
    _wait_until(
        lambda: nginx.fetch() and log.read_text().splitlines()[0] != first,
        "the log is cut to size",
        timeout=120,
    )
    last = log.read_text().rsplit("timestamp: ", 1)[1]
    _wait_until(
        lambda: nginx.fetch()
        and log.read_text().rsplit("timestamp: ", 1)[1] != last,
        "the log is still written",
    )
    assert _open_to_others(nginx) == []


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
