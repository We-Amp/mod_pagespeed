#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A cache and a log folder that exist already, are root's and open to everyone.

A Kubernetes emptyDir is one, and so is a folder made by hand with chmod 777.
The server closes them to others when it starts as root, and its workers, which
run as another user, go on writing to them: a purge works and the statistics
log grows, after the start, a reload and a second start. When the workers cannot
be made the owner, the folders stay open and the log says so.

Starts its own nginx or Apache as root on its own directory. Needs root, or
sudo without a password.
"""

import grp
import os
import pwd
import re
import stat
import subprocess
import time

import pytest

from system.test_flush_file_is_purge_record import (  # noqa: F401  (server: a fixture)
    WORKER,
    Apache,
    _alive,
    _wait_until,
    server,
)

SUDO = [] if os.name == "nt" or os.geteuid() == 0 else ["sudo", "-n"]
LINES = [
    "RewriteLevel PassThrough",
    "EnableCachePurge on",
    "PurgeMethod PURGE",
    "Statistics on",
    "StatisticsLogging on",
    "StatisticsLoggingIntervalMs 100",
]


def _root(*argv):
    return subprocess.run(
        [*SUDO, *map(str, argv)], capture_output=True, text=True, timeout=60
    )


def _configure(server, logs, extra=()):  # noqa: F811
    base = server.base
    lines = [f"FileCachePath {server.cache}", f"LogDir {logs}", *LINES, *extra]
    if isinstance(server, Apache):
        options = "\n".join(f"ModPagespeed{line}" for line in lines)
        server.conf.write_text(
            f"""{server.modules}
User {server.user[0]}
Group {server.user[1]}
ServerName localhost
Listen 127.0.0.1:{server.port}
PidFile {server.pid_file}
DefaultRuntimeDir {base}
ErrorLog {server.log}
LogLevel info
DocumentRoot {base}/htdocs
<Directory {base}/htdocs>
  Require all granted
</Directory>
ModPagespeed on
{options}
"""
        )
        return
    options = "\n  ".join(f"pagespeed {line};" for line in lines)
    server.conf.write_text(
        f"""{server.load_module}
user {server.user[0]} {server.user[1]};
worker_processes 1;
pid {server.pid_file};
error_log {server.log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  fastcgi_temp_path {base}/fastcgi;
  uwsgi_temp_path {base}/uwsgi;
  scgi_temp_path {base}/scgi;
  pagespeed on;
  {options}
  server {{ listen 127.0.0.1:{server.port}; root {base}/htdocs; }}
}}
"""
    )


@pytest.fixture
def root_server(server):  # noqa: F811
    """The server, started as root with workers that run as WORKER."""
    if _root("true").returncode != 0:
        pytest.skip("needs root, or sudo without a password")
    worker = pwd.getpwnam(WORKER)
    server.user = (WORKER, grp.getgrgid(worker.pw_gid).gr_name)
    server.worker_uid = worker.pw_uid
    server.worker_gid = worker.pw_gid
    plain_command = server.command

    def stop():
        if server.master is not None and _alive(server.master):
            # Our own master, by the pid file it wrote.
            _root("kill", "-TERM", server.master)
            _wait_until(lambda: not _alive(server.master), "the server stops")
        server.master = None
        _root("rm", "-f", server.pid_file)

    server.command = lambda *args: [*SUDO, *plain_command(*args)]
    server.reload = lambda: _root("kill", f"-{int(server.RELOAD)}", server.master)
    server.stop = stop
    yield server
    stop()
    # pytest removes the directory as the user that runs it.
    _root("chown", "-R", f"{os.geteuid()}:{os.getegid()}", server.base)


def _make(path, mode, owner="0:0"):
    path.mkdir(exist_ok=True)
    assert _root("chown", owner, path).returncode == 0
    assert _root("chmod", mode, path).returncode == 0


def _assert_workers_write(server, logs):  # noqa: F811
    record = server.cache / "cache.purge"
    before = record.stat().st_mtime_ns if record.exists() else 0
    time.sleep(0.05)
    assert server.status("PURGE", "/a.txt") == 200, server.log_text()[-3000:]
    assert record.stat().st_mtime_ns > before
    log = logs / "stats_log_global"
    size = log.stat().st_size if log.exists() else 0
    _wait_until(
        lambda: server.answers() and log.exists() and log.stat().st_size > size,
        "a line in the statistics log",
        timeout=20,
    )


def _reload_and_wait(server):  # noqa: F811
    children = lambda: set(  # noqa: E731
        subprocess.run(
            ["ps", "-o", "pid=", "--ppid", str(server.master)],
            capture_output=True, text=True, timeout=15,
        ).stdout.split()
    )
    old = children()
    server.reload()
    _wait_until(
        lambda: children() and not children() & old and server.answers(),
        "the reload replaces the workers",
    )


@pytest.mark.requires_module
@pytest.mark.parametrize("group", ["own", "root"])
@pytest.mark.parametrize("owner", ["root", "daemon"])
def test_workers_go_on_writing(root_server, owner, group):
    server = root_server  # noqa: F811
    if group == "root":
        server.user = (server.user[0], "root")
    logs = server.base / "pagespeed_log"
    _make(server.cache, "0777", owner)
    _make(logs, "0777", owner)
    _configure(server, logs)
    server.start()
    _assert_workers_write(server, logs)
    _reload_and_wait(server)
    _assert_workers_write(server, logs)
    for folder in (server.cache, logs):
        st = folder.stat()
        assert stat.S_IMODE(st.st_mode) == 0o755, folder
        assert st.st_uid == server.worker_uid, folder
    # A pod gets its folder open again at every start.
    server.stop()
    _make(server.cache, "0777", owner)
    _make(logs, "0777", owner)
    server.start()
    _assert_workers_write(server, logs)
    assert not re.findall(r"exit(?:ed on)? signal \w+", server.log_text())


@pytest.mark.requires_module
@pytest.mark.parametrize("why", ["not-permitted", "other-files"])
def test_folders_stay_open_that_the_workers_cannot_own(root_server, why):
    server = root_server  # noqa: F811
    if not isinstance(server, Apache):
        pytest.skip("nginx gives a configured folder to its workers or does not start")
    logs = server.base / "pagespeed_log"
    owner = "root"
    if why == "not-permitted":
        # As on a network share, or in a container without this permission.
        drop = ["setpriv", "--inh-caps=-chown", "--bounding-set=-chown"]
        if _root(*drop, "true").returncode != 0:
            pytest.skip("needs setpriv")
        plain = server.command
        server.command = lambda *args: [*SUDO, *drop, *plain(*args)[len(SUDO):]]
    else:
        owner = "daemon"
    for folder in (server.cache, logs):
        _make(folder, "0777")
        (folder / "other").write_text("x")
        _make(folder, "0777", owner)
    _configure(server, logs)
    server.start()
    _assert_workers_write(server, logs)
    _reload_and_wait(server)
    _assert_workers_write(server, logs)
    for folder in (server.cache, logs):
        assert stat.S_IMODE(folder.stat().st_mode) == 0o777, folder
        assert f"can write to {folder}. It stays open" in server.log_text()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
