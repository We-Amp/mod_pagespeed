#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A graceful reload finishes the requests that are open.

nginx's old worker process stops accepting connections at a reload and leaves
once its open requests are answered.  Each case opens one request, reloads, and
only then lets the request go on: the client sends the rest of it, or the
backend the rest of its answer.  No case depends on load or luck.
"""

import http.server
import os
import pathlib
import re
import shutil
import signal
import socket
import struct
import subprocess
import threading
import time

import pytest

from pagespeed_test_framework.ports import reserve_port

PAGE = b"<html><head></head><body>" + b"<p>text</p>\n" * 2000 + b"</body></html>"
JSON = b'{"a": 1}' * 500
CSS = b".rule { color: #123456; margin: 0px 0px 0px 0px; }\n" * 200
END = b"Host: t.test\r\nConnection: close\r\n"


class _Backend(http.server.ThreadingHTTPServer):
    """Holds an answer, or its second half, until `go` is set."""

    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), _Handler)
        self.go = threading.Event()
        self.reached = threading.Event()


class _Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        self.rfile.read(int(self.headers.get("Content-Length") or 0))
        kind, body = "text/html", PAGE
        if ".json" in self.path:
            kind, body = "application/json", JSON
        elif ".css" in self.path:
            kind, body = "text/css", CSS
        elif "linked" in self.path:
            body = PAGE.replace(b"</head>", b'<link rel="stylesheet" href="/slow2.css"></head>')
        first = 0
        if "half" in self.path:
            first = len(body) // 2
        elif "slow" in self.path:
            self._wait()
        self.send_response(200)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "max-age=600")
        self.end_headers()
        if first:
            self.wfile.write(body[:first])
            self.wfile.flush()
            self._wait()
        self.wfile.write(body[first:])

    do_POST = do_GET

    def _wait(self):
        self.server.reached.set()
        self.server.go.wait(60)

    def log_message(self, *args):
        pass


class _Nginx:
    def __init__(self, root, backend):
        self.root = root
        self.backend = backend
        self.process = None
        self.killed_at_stop = False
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
        (root / "www" / "s.css").write_bytes(CSS)
        (root / "cache").mkdir()
        self.port = reserve_port()

    def write(self, pagespeed="pagespeed on;", main="", listen="", generation=0,
              servers="", end=""):
        user = "user root;" if os.geteuid() == 0 else ""
        origin = f"http://127.0.0.1:{self.backend.server_address[1]}"
        # Replaced as a whole: nginx may still be reading the previous one.
        (self.root / "next.conf").write_text(f"""{self.load_module}
{user}
worker_processes 1;
{main}
pid {self.root}/nginx.pid;
error_log {self.root}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {self.root}/t1; proxy_temp_path {self.root}/t2;
  fastcgi_temp_path {self.root}/t3; uwsgi_temp_path {self.root}/t4;
  scgi_temp_path {self.root}/t5;
  types {{ text/css css; text/html html; }}
  pagespeed FileCachePath {self.root}/cache;
  pagespeed StatisticsPath /ps_statistics;
  server {{
    listen 127.0.0.1:{self.port} {listen};
    server_name t.test;
    {pagespeed}
    pagespeed MapOriginDomain {origin} http://t.test:{self.port};
    pagespeed MapOriginDomain {origin} http://t.test;
    location / {{ proxy_pass {origin}; }}
    location = /generation {{ return 200 "{generation}"; }}
    location /files/ {{ alias {self.root}/www/; }}
    location /ps_statistics {{ }}
  }}
  server {{
    listen 127.0.0.1:{self.port};
    server_name proxied.test;
    pagespeed on;
    pagespeed MapProxyDomain http://proxied.test/p {origin};
    pagespeed MapProxyDomain http://proxied.test:{self.port}/p {origin};
    root {self.root}/none;
  }}
{servers}
}}
{end}
""")
        os.replace(self.root / "next.conf", self.root / "nginx.conf")

    def command(self, *extra):
        return [self.binary, "-p", str(self.root), "-e", "stderr", "-c",
                str(self.root / "nginx.conf"), *extra]

    def start(self, **conf):
        self.write(**conf)
        with open(self.root / "stderr.log", "wb") as err:
            self.process = subprocess.Popen(
                self.command("-g", "daemon off;"), stdout=subprocess.DEVNULL, stderr=err)
        deadline = time.time() + 30
        while time.time() < deadline:
            assert self.process.poll() is None, (self.root / "stderr.log").read_text()
            # The port is open before nginx handles signals: a reload sent then
            # ends the master process.  The first worker comes after both.
            if self.workers():
                self.connect().close()
                return
            time.sleep(0.05)
        pytest.fail(f"nginx did not start in time\n{self.state()}")

    def connect(self):
        return socket.create_connection(("127.0.0.1", self.port), 20)

    def log(self):
        return (self.root / "error.log").read_text(errors="replace")

    def reload(self):
        """Returns once the old worker process has begun to stop."""
        old = self.workers()
        stops = self.log().count("gracefully shutting down")
        self.process.send_signal(signal.SIGHUP)
        deadline = time.time() + 30
        while not (self.log().count("gracefully shutting down") > stops
                   and self.workers() - old):
            if time.time() > deadline:
                pytest.fail(f"the reload did not happen; workers before: {old}\n{self.state()}")
            time.sleep(0.05)
        return old

    def state(self):
        """The end of the log, and what the master and its workers are doing."""
        parts = ["\n".join(self.log().splitlines()[-40:])]
        parts.append(self._run("ps", "-eo", "pid,ppid,etimes,stat,wchan:30,args"))
        for pid in [self.process.pid, *sorted(self.workers())]:
            if shutil.which("gdb"):
                parts.append(self._run("gdb", "-p", str(pid), "-batch", "-ex",
                                       "thread apply all bt 25"))
        return "\n".join(parts)

    @staticmethod
    def _run(*command):
        out = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                             universal_newlines=True, errors="replace", timeout=60).stdout
        return "\n".join(line[:200] for line in out.splitlines()
                         if command[0] != "ps" or "nginx" in line)

    def workers(self):
        out = subprocess.run(["ps", "-eo", "pid=,ppid="], stdout=subprocess.PIPE,
                             universal_newlines=True, timeout=15, check=True).stdout
        pairs = [line.split() for line in out.splitlines()]
        return {int(pid) for pid, parent in pairs if int(parent) == self.process.pid}

    @staticmethod
    def until(condition, message, seconds=30):
        deadline = time.time() + seconds
        while time.time() < deadline:
            if condition():
                return
            time.sleep(0.05)
        pytest.fail(message)

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(40)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()


@pytest.fixture
def nginx(tmp_path):
    backend = _Backend()
    threading.Thread(target=backend.serve_forever, daemon=True).start()
    server = _Nginx(tmp_path, backend)
    yield server
    backend.go.set()
    server.stop()
    backend.shutdown()
    if not server.killed_at_stop and (tmp_path / "error.log").exists():
        assert "exited on signal" not in server.log()
        assert "open socket" not in server.log()


def _answer(connection):
    """(status, body) of the one answer on a connection nginx then closes;
    status None: closed without an answer, body None: cut off."""
    data = b""
    try:
        while True:
            piece = connection.recv(65536)
            if not piece:
                break
            data += piece
    except ConnectionError:
        pass
    head, _, body = data.partition(b"\r\n\r\n")
    if not head:
        return None, None
    status = int(head.split()[1])
    length = re.search(rb"(?i)\r\ncontent-length: *(\d+)", head)
    if length:
        return status, body if len(body) == int(length.group(1)) else None
    if re.search(rb"(?i)\r\ntransfer-encoding: *chunked", head):
        out = b""
        while body:
            size, _, body = body.partition(b"\r\n")
            size = int(size, 16)
            if size == 0:
                return status, out
            out, body = out + body[:size], body[size + 2:]
        return status, None
    return status, body


MODES = pytest.mark.parametrize("pagespeed", ["pagespeed on;", "", "pagespeed unplugged;"],
                                ids=["on", "default", "unplugged"])


@pytest.mark.nginx_only
class TestReloadFinishesRequests:

    @MODES
    @pytest.mark.parametrize("path,body", [("/files/s.css", None), ("/x.json", JSON)],
                             ids=["file", "proxied"])
    def test_header_completed_after_the_reload(self, nginx, pagespeed, path, body):
        nginx.start(pagespeed=pagespeed)
        with nginx.connect() as connection:
            connection.sendall(b"GET " + path.encode() + b" HTTP/1.1\r\n")
            time.sleep(0.3)  # nginx has read the first line
            nginx.reload()
            connection.sendall(END + b"\r\n")
            status, seen = _answer(connection)
        assert status == 200
        assert seen and (body is None or seen == body)

    @MODES
    @pytest.mark.parametrize("path", ["/half.html", "/slow.html", "/slow.json", "/half.json"])
    def test_backend_answers_after_the_reload(self, nginx, pagespeed, path):
        nginx.start(pagespeed=pagespeed)
        self._open_across_reload(nginx, b"GET " + path.encode() + b" HTTP/1.1\r\n" + END + b"\r\n",
                                 PAGE if "html" in path else JSON)

    def test_post_answered_after_the_reload(self, nginx):
        nginx.start()
        self._open_across_reload(
            nginx, b"POST /half.html HTTP/1.1\r\n" + END + b"Content-Length: 3\r\n\r\na=1", PAGE)

    def test_two_reloads(self, nginx):
        nginx.start()
        self._open_across_reload(nginx, b"GET /half.html HTTP/1.1\r\n" + END + b"\r\n", PAGE,
                                 reloads=2)

    def _open_across_reload(self, nginx, request, body, reloads=1):
        with nginx.connect() as connection:
            connection.sendall(request)
            assert nginx.backend.reached.wait(20)
            time.sleep(0.3)  # nginx has read what the backend sent so far
            old = set()
            for _ in range(reloads):
                old |= nginx.reload()
            nginx.backend.go.set()
            status, seen = _answer(connection)
        assert status == 200
        assert seen is not None, "the answer was cut off"
        assert seen.count(b"text") == body.count(b"text")
        assert seen.endswith(body[-7:])
        nginx.until(lambda: not nginx.workers() & old, "an old worker process stayed")

    def test_pagespeed_resource_after_the_reload(self, nginx):
        """The module answers this one itself, from a file it must fetch."""
        nginx.start()
        with nginx.connect() as connection:
            connection.sendall(b"GET /slow.css.pagespeed.ce.0.css HTTP/1.1\r\n" + END + b"\r\n")
            assert nginx.backend.reached.wait(20)
            old = nginx.reload()
            time.sleep(1)
            nginx.backend.go.set()
            status, seen = _answer(connection)
        assert (status, seen) == (200, CSS)
        nginx.until(lambda: not nginx.workers() & old, "an old worker process stayed")

    @pytest.mark.parametrize("path", [
        "/x.html", "/files/s.css", "/x.css", "/a.css.pagespeed.ce.0.css",
        "/p/x.css", "/ps_statistics", "/ngx_pagespeed_beacon?url=http%3A%2F%2Ft.test%2F",
        "/pagespeed_static/1.JiBnMqyl6S.gif",
    ])
    def test_each_class_completed_after_the_reload(self, nginx, path):
        """The answer is the one a worker process gives that is not stopping."""
        nginx.start()
        end = END.replace(b"t.test", b"proxied.test") if path.startswith("/p/") else END

        def fetch(between):
            with nginx.connect() as connection:
                connection.sendall(b"GET " + path.encode() + b" HTTP/1.1\r\n")
                time.sleep(0.3)
                between()
                connection.sendall(end + b"\r\n")
                return _answer(connection)

        status, body = fetch(lambda: None)
        assert status in (200, 204) and body is not None
        across, across_body = fetch(nginx.reload)
        assert across == status and across_body is not None
        assert bool(across_body) == bool(body)

    def test_http2_stream(self, nginx):
        nginx.write(listen="http2")
        if subprocess.run(nginx.command("-t"), stdout=subprocess.DEVNULL,
                          stderr=subprocess.DEVNULL, timeout=60).returncode:
            pytest.skip("this nginx has no HTTP/2 module")
        nginx.start(listen="http2")

        def frame(kind, flags, stream, payload):
            return struct.pack(">I", len(payload))[1:] + bytes([kind, flags]) + struct.pack(
                ">I", stream) + payload

        def field(index, value):  # literal, name from the static table
            return bytes([index, len(value)]) + value

        headers = b"\x82\x86" + field(4, b"/half.html") + field(1, b"t.test")
        with nginx.connect() as connection:
            connection.sendall(b"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n" + frame(4, 0, 0, b"")
                               + frame(1, 5, 1, headers))
            assert nginx.backend.reached.wait(20)
            time.sleep(0.3)
            nginx.reload()
            nginx.backend.go.set()
            stream = connection.makefile("rb")
            body, ended = b"", False
            while not ended:
                head = stream.read(9)
                if len(head) < 9:
                    break
                payload = stream.read(int.from_bytes(head[:3], "big"))
                assert head[3] != 3, "the stream was reset"
                if int.from_bytes(head[5:9], "big") == 1:
                    body += payload if head[3] == 0 else b""
                    ended = head[3] in (0, 1) and bool(head[4] & 1)
        assert ended, "the connection was closed before the end of the page"
        assert body.count(b"text") == PAGE.count(b"text")


@pytest.mark.nginx_only
class TestOldWorkerLeaves:

    def _open(self, nginx, path):
        connection = nginx.connect()
        connection.sendall(b"GET " + path + b" HTTP/1.1\r\n" + END + b"\r\n")
        assert nginx.backend.reached.wait(20)
        time.sleep(0.3)
        return connection

    @pytest.mark.parametrize("path", [b"/half.html", b"/slow.css.pagespeed.ce.0.css"],
                             ids=["page", "module_fetch"])
    def test_worker_shutdown_timeout(self, nginx, path):
        """The backend hangs, for nginx or for the module's own fetch."""
        nginx.start(main="worker_shutdown_timeout 2s;",
                    pagespeed="pagespeed on; pagespeed FetcherTimeoutMs 30000;")
        if path != b"/half.html":
            # A page whose stylesheet hangs too: a rewrite is in progress.
            with nginx.connect() as page:
                page.sendall(b"GET /linked.html HTTP/1.1\r\n" + END + b"\r\n")
                assert _answer(page)[0] == 200
        with self._open(nginx, path):
            old = nginx.reload()
            begin = time.monotonic()
            nginx.until(lambda: not nginx.workers() & old, "the old worker process stayed", 50)
            took = time.monotonic() - begin
        # Well under the 30 s that the fetch, or the module's wait for it at the
        # end of a worker process without a time limit, would take.
        assert took < 20

    def test_nothing_open(self, nginx):
        nginx.start()
        nginx.backend.go.set()
        took = []
        # A busy machine can delay one of them. The limit stays under the five
        # seconds that a worker process waits for a rewrite still open at its
        # end: that wait would come back at every reload.
        while len(took) < 3 and (not took or took[-1] > 3):
            with nginx.connect() as connection:
                connection.sendall(b"GET /x.html HTTP/1.1\r\n" + END + b"\r\n")
                assert _answer(connection)[0] == 200
            time.sleep(0.5)
            old = nginx.reload()
            begin = time.monotonic()
            nginx.until(lambda: not nginx.workers() & old, "the old worker process stayed")
            took.append(time.monotonic() - begin)
        assert took[-1] <= 3, f"the old worker processes stayed for {took} s"

    def test_fast_stop(self, nginx):
        nginx.start()
        with self._open(nginx, b"/half.html"):
            begin = time.monotonic()
            # nginx kills a worker process that is not gone after a second.
            nginx.killed_at_stop = True
            nginx.process.terminate()
            nginx.process.wait(40)
        assert time.monotonic() - begin < 20  # the backend holds its answer for 60

    def test_sixty_reloads(self, nginx):
        """No worker process stays behind, whatever was open."""
        nginx.start()
        nginx.backend.go.set()
        for _ in range(60):
            with nginx.connect() as connection:
                connection.sendall(b"GET /x.html HTTP/1.1\r\n")
                time.sleep(0.05)
                nginx.reload()
                connection.sendall(END + b"\r\n")
                assert _answer(connection)[0] == 200
        nginx.until(lambda: len(nginx.workers()) == 1, "old worker processes stayed")


# The signals nginx's master process handles.
MASTER_SIGNALS = [signal.SIGHUP, signal.SIGINT, signal.SIGQUIT, signal.SIGUSR1,
                  signal.SIGUSR2, signal.SIGALRM, signal.SIGTERM, signal.SIGCHLD,
                  signal.SIGWINCH, signal.SIGIO]


def _blocked(pid):
    """{thread id: the MASTER_SIGNALS it blocks}"""
    masks = {}
    for task in pathlib.Path(f"/proc/{pid}/task").iterdir():
        mask = int(re.search(r"SigBlk:\s*(\w+)", (task / "status").read_text()).group(1), 16)
        masks[int(task.name)] = [s for s in MASTER_SIGNALS if mask >> (s - 1) & 1]
    return masks


class TestSignals:
    """A signal another thread of the master process takes does not wake nginx."""

    REFUSED = {
        "servers": "".join(f"server {{ listen 127.0.0.1:1; server_name s{i}.test; }}\n"
                           for i in range(400)),
        "end": "no_such_directive;"}

    @staticmethod
    def _others_block_all(nginx):
        masks = _blocked(nginx.process.pid)
        masks.pop(nginx.process.pid)
        assert all(blocked == MASTER_SIGNALS for blocked in masks.values()), masks

    def _refuse(self, nginx):
        nginx.write(**self.REFUSED)
        tries = nginx.log().count("reconfiguring")
        nginx.process.send_signal(signal.SIGHUP)
        deadline = time.time() + 30
        while nginx.log().count("reconfiguring") <= tries:
            assert time.time() < deadline, "no reload"
            time.sleep(0.0005)

    def test_only_the_main_thread_takes_signals(self, nginx):
        nginx.start()
        self._others_block_all(nginx)
        nginx.reload()
        self._others_block_all(nginx)
        self._refuse(nginx)
        nginx.until(lambda: "no_such_directive" in nginx.log(), "not refused")
        self._others_block_all(nginx)

    @pytest.mark.parametrize("start", range(20))
    def test_reload_right_after_a_refused_one(self, nginx, start):
        """The refused one starts no worker, so no worker's end wakes nginx."""
        nginx.start()
        self._refuse(nginx)
        nginx.write(generation=1)
        nginx.process.send_signal(signal.SIGHUP)

        def generation():
            with nginx.connect() as connection:
                connection.sendall(b"GET /generation HTTP/1.1\r\n" + END + b"\r\n")
                return _answer(connection)[1]

        deadline = time.time() + 10
        while generation() != b"1":
            assert time.time() < deadline, f"the reload was ignored\n{nginx.state()}"
            time.sleep(0.05)

    def test_worker_takes_its_signals(self, nginx):
        nginx.start()
        for number in (signal.SIGQUIT, signal.SIGTERM):
            worker, = nginx.workers()
            nginx.until(lambda: _blocked(worker)[worker] == [], "the worker blocks signals")
            os.kill(worker, number)
            nginx.until(lambda: nginx.workers() - {worker} and worker not in nginx.workers(),
                        f"the worker ignored signal {number}")
        worker, = nginx.workers()
        nginx.until(lambda: _blocked(worker)[worker] == [], "the worker blocks signals")
        log = nginx.root / "error.log"
        log.rename(nginx.root / "old.log")
        os.kill(worker, signal.SIGUSR1)
        nginx.until(log.exists, "the worker did not reopen its log")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
