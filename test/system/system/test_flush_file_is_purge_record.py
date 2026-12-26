#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""CacheFlushFilename cache.flush with EnableCachePurge on never stops a server.

The file then holds the purge record, so touching it does not empty the cache.
Whatever BlockPurges says, the configuration test passes, the server starts, a
reload keeps it running, the log says which line to remove, and purges that are
blocked stay blocked.

Starts its own nginx or Apache on its own directory.
"""

import grp
import http.client
import os
import pwd
import re
import shutil
import signal
import socket
import subprocess
import time

import pytest

WARNING = "Touching {cache}/cache.flush does not empty the cache"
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


class Server:
    """A server with one site; `glob` and `site` are the BlockPurges values of
    the server-wide configuration and of the site, None where it is not set."""

    def __init__(self, base):
        self.base = base
        self.cache = base / "cache"
        self.cache.mkdir()
        self.conf = base / "server.conf"
        self.pid_file = base / "server.pid"
        self.log = base / "error.log"
        self.master = None
        self.user = None
        if os.geteuid() == 0:
            worker = pwd.getpwnam(WORKER)
            self.user = (WORKER, grp.getgrgid(worker.pw_gid).gr_name)
            os.chown(self.cache, worker.pw_uid, worker.pw_gid)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]

    def run(self, *args):
        return subprocess.run(
            self.command(*args), capture_output=True, text=True, timeout=120
        )

    def start(self):
        r = self.run(*self.START)
        assert r.returncode == 0, r.stderr + self.log_text()
        _wait_until(
            lambda: self.pid_file.exists() and self.pid_file.read_text().strip(),
            f"the server writes its pid file; its log: {self.log_text()}",
        )
        self.master = int(self.pid_file.read_text())
        _wait_until(self.answers, "the server answers")

    def reload(self):
        os.kill(self.master, self.RELOAD)

    def stop(self):
        if self.master is not None and _alive(self.master):
            # Our own master, by the pid file it wrote.
            os.kill(self.master, signal.SIGTERM)
            _wait_until(lambda: not _alive(self.master), "the server stops")
        self.master = None

    def log_text(self):
        return self.log.read_text(errors="replace") if self.log.exists() else ""

    def status(self, method, path):
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        try:
            connection.request(method, path)
            return connection.getresponse().status
        finally:
            connection.close()

    def answers(self):
        try:
            return self.status("GET", "/a.txt") == 200
        except OSError:
            return False


class Nginx(Server):
    START = ()
    RELOAD = signal.SIGHUP

    def __init__(self, base, binary, load_module):
        super().__init__(base)
        self.binary = binary
        self.load_module = load_module

    def command(self, *args):
        return [
            self.binary, "-p", str(self.base), "-e", str(self.log),
            "-c", str(self.conf), *args,
        ]

    def configure(self, glob, site):
        def line(value):
            return f"pagespeed BlockPurges {value};" if value else ""

        base = self.base
        user = f"user {self.user[0]} {self.user[1]};" if self.user else ""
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
  pagespeed EnableCachePurge on;
  pagespeed PurgeMethod PURGE;
  pagespeed CacheFlushFilename cache.flush;
  {line(glob)}
  server {{
    listen 127.0.0.1:{self.port};
    root {base}/htdocs;
    {line(site)}
  }}
}}
"""
        )


class Apache(Server):
    START = ("-k", "start")
    RELOAD = signal.SIGUSR1

    def __init__(self, base, binary, modules):
        super().__init__(base)
        self.binary = binary
        self.modules = modules

    def command(self, *args):
        return [self.binary, "-d", str(self.base), "-f", str(self.conf), *args]

    def configure(self, glob, site):
        def line(value):
            return f"ModPagespeedBlockPurges {value}" if value else ""

        base = self.base
        user = f"User {self.user[0]}\nGroup {self.user[1]}" if self.user else ""
        self.conf.write_text(
            f"""{self.modules}
{user}
ServerName localhost
Listen 127.0.0.1:{self.port}
PidFile {self.pid_file}
DefaultRuntimeDir {base}
ErrorLog {self.log}
LogLevel info
DocumentRoot {base}/htdocs
<Directory {base}/htdocs>
  Require all granted
</Directory>
ModPagespeed on
ModPagespeedFileCachePath {self.cache}
ModPagespeedEnableCachePurge on
ModPagespeedPurgeMethod PURGE
ModPagespeedCacheFlushFilename cache.flush
{line(glob)}
<VirtualHost 127.0.0.1:{self.port}>
  DocumentRoot {base}/htdocs
  {line(site)}
</VirtualHost>
"""
        )


def _nginx(base):
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    load_module = "\n".join(
        re.findall(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    )
    return Nginx(base, binary, load_module)


def _apache(base):
    binary = shutil.which("apache2") or "/usr/sbin/apache2"
    enabled = "/etc/apache2/mods-enabled"
    if not os.path.exists(binary) or not os.path.exists(f"{enabled}/pagespeed.load"):
        pytest.skip("run via run_system_tests.sh (Debian's Apache with the module)")
    # What the module and this configuration need, as the lane loads it.
    names = sorted(
        f for f in os.listdir(enabled)
        if re.fullmatch(r"(mpm_\w+|authz_core|pagespeed)\.load", f)
    )
    return Apache(base, binary, "\n".join(f"Include {enabled}/{n}" for n in names))


@pytest.fixture
def server(tmp_path, server_config):
    base = tmp_path / "flush_file"
    (base / "htdocs").mkdir(parents=True)
    (base / "htdocs" / "a.txt").write_text("a\n")
    # The workers are another user when the test runs as root.
    for directory in (tmp_path.parent.parent, tmp_path.parent, tmp_path, base):
        if os.stat(directory).st_uid == os.geteuid():
            os.chmod(directory, 0o755)
    if server_config.server_type == "nginx":
        instance = _nginx(base)
    elif server_config.server_type in ("apache", "auto"):
        instance = _apache(base)
    else:
        pytest.skip("starts its own nginx or Apache")
    yield instance
    instance.stop()


# (server-wide value, the site's value, the answer to a purge of one URL)
CASES = [
    pytest.param(None, None, 200, id="not-set"),
    pytest.param(None, "none", 200, id="none"),
    pytest.param(None, "whole", 200, id="whole"),
    pytest.param(None, "all", 403, id="all"),
    pytest.param("all", None, 403, id="inherited"),
    pytest.param("all", "none", 200, id="site-opens"),
]


@pytest.mark.requires_module
@pytest.mark.parametrize("glob, site, purge", CASES)
def test_the_server_starts_and_says_what_to_remove(server, glob, site, purge):
    server.configure(glob, site)
    r = server.run("-t")
    assert r.returncode == 0, r.stderr + server.log_text()

    server.start()
    log = server.log_text()
    assert WARNING.format(cache=server.cache) in log, log
    assert "remove the CacheFlushFilename line, reload the server" in log
    assert server.status("PURGE", "/a.txt") == purge
    blocking = ("whole", "all")
    # Apache's main server is a site too, with the same cache directory: a
    # whole purge takes the permission of both.
    refused = (site or glob) in blocking or (
        isinstance(server, Apache) and glob in blocking
    )
    assert server.status("PURGE", "/*") == (403 if refused else 200)


@pytest.mark.requires_module
def test_a_reload_with_blocked_purges_keeps_the_server_running(server):
    server.configure(None, None)
    server.start()
    assert server.status("PURGE", "/a.txt") == 200

    server.configure(None, "all")
    server.reload()
    _wait_until(
        lambda: server.answers() and server.status("PURGE", "/a.txt") == 403,
        f"the new configuration is in force; the log: {server.log_text()}",
    )
    assert _alive(server.master)


@pytest.mark.requires_module
def test_a_purge_that_cannot_be_recorded_is_no_success(server):
    """Scripts that send PURGE look at the status."""
    server.configure(None, None)
    server.start()
    record = server.cache / "cache.flush"
    if record.exists():
        record.unlink()
    record.mkdir()  # so that no file can take this name
    for target in ("/a.txt", "/*"):
        assert server.status("PURGE", target) == 503, server.log_text()[-3000:]
    record.rmdir()
    for target in ("/a.txt", "/*"):
        assert server.status("PURGE", target) == 200, server.log_text()[-3000:]


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
