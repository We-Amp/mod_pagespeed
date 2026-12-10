#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the Apache provider's settle(), without a server.

settle() must not return while a request the provider has an answer for has
no access log line yet: httpd writes that line after the request's HTML
cache commit, so returning earlier would let a row read the volume before
the commit.

The reload's generation probes are waited for the same way, but only the
ones the new generation answered: a child of the previous generation may
still take a probe right after the signal and log it elsewhere.

Run with: python -m pytest -v test_daemon_html_provider_apache.py
"""

import os
import tempfile
import threading
import time

import pytest

from pagespeed_test_framework import daemon_html_provider_apache as apache
from pagespeed_test_framework.daemon_html_provider_apache import ApacheProvider


def _provider(log_path: str) -> ApacheProvider:
    p = ApacheProvider.__new__(ApacheProvider)
    p.access_log = log_path
    p.answered = {}
    p.answered_what = {}
    p.answered_lock = threading.Lock()
    p.log_offset = 0
    p.settle_timeout_s = 0.3
    return p


@pytest.fixture
def log_path():
    fd, path = tempfile.mkstemp()
    os.close(fd)
    yield path
    os.unlink(path)


def test_an_answered_request_without_a_line_holds_settle(log_path):
    p = _provider(log_path)
    p.answered = {40001: 1}
    with pytest.raises(AssertionError, match="never finished"):
        p.settle()


def test_settle_returns_once_the_line_is_there(log_path):
    p = _provider(log_path)
    p.answered = {40001: 1}
    p.settle_timeout_s = 5

    def write_later():
        time.sleep(0.2)
        with open(log_path, "a") as f:
            f.write("40001 200 GET /page\n")

    t = threading.Thread(target=write_later)
    t.start()
    start = time.monotonic()
    p.settle()
    t.join()
    assert time.monotonic() - start >= 0.15


def test_a_second_request_on_the_same_port_needs_its_own_line(log_path):
    p = _provider(log_path)
    with open(log_path, "a") as f:
        f.write("40001 200 GET /page\n")
    p.answered = {40001: 2}
    with pytest.raises(AssertionError):
        p.settle()


def test_lines_before_the_window_do_not_count(log_path):
    with open(log_path, "a") as f:
        f.write("40001 410 GET /__dhc_generation_1\n")
    p = _provider(log_path)
    p.log_offset = os.path.getsize(log_path)
    p.answered = {40001: 1}
    with pytest.raises(AssertionError):
        p.settle()


class _FakeServer:
    """Answers each probe with the next (status, line) of a script: line is
    the access log line the answer writes to the row's log (None: written
    in another vhost's log, or not yet), with {port} for the client port."""

    def __init__(self, log_path, script):
        self.log_path = log_path
        self.script = list(script)
        self.port = 50000

    def connect(self, host):
        self.port += 1
        server, port = self, self.port

        class Sock:
            def getsockname(self):
                return ("127.0.0.1", port)

        class Answer:
            def __init__(self, status):
                self.status = status

            def read(self):
                return b""

            def getheaders(self):
                return []

        class Conn:
            sock = Sock()

            def putrequest(self, method, path, **kw):
                self.path = path

            def putheader(self, name, value):
                pass

            def endheaders(self):
                pass

            def getresponse(self):
                status, line = server.script.pop(0)
                if line is not None:
                    with open(server.log_path, "a") as f:
                        f.write(line.format(port=port, path=self.path) + "\n")
                return Answer(status)

            def close(self):
                pass

        return Conn()


def _reloading_provider(log_path, script, monkeypatch, vhost=None):
    p = _provider(log_path)
    p.generation = 7
    p.live = {"vhost": vhost or {}}
    p.tested_shapes = {"shape"}
    p.process_ports = {}
    server = _FakeServer(log_path, script)
    p._connect = server.connect
    p._parent_pid = lambda: 4242
    monkeypatch.setattr(apache.subprocess, "run",
                        lambda *a, **kw: apache.subprocess.CompletedProcess(a, 0, "", ""))
    return p


NEW = (410, "{port} 410 GET {path} 9001")


def test_a_probe_the_previous_generation_answered_elsewhere_is_not_waited_for(
        log_path, monkeypatch):
    # Right after the signal a child of the previous generation takes the
    # first probe; the row's host moved to another listener with this
    # reload, so the old configuration answers it in another vhost (404)
    # and logs it there. The new generation answers the next five.
    p = _reloading_provider(log_path, [(404, None)] + [NEW] * 5, monkeypatch)
    p._graceful("shape")
    p.settle()
    assert sum(p.answered.values()) == 5


def test_an_unfinished_new_generation_probe_still_holds_settle(log_path, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 4 + [(410, None)], monkeypatch)
    p._graceful("shape")
    with pytest.raises(AssertionError, match=r"never finished.*410 GET /__dhc_generation_7"):
        p.settle()


def test_a_stray_previous_generation_line_does_not_end_a_portless_settle(
        log_path, monkeypatch):
    # htaccess-keyed-address: settle() compares totals only. The previous
    # generation's answer is logged in the row's own log (same vhost), the
    # new generation's last probe is not there yet: settle() must wait.
    p = _reloading_provider(
        log_path, [(404, "0 404 GET {path} 8001")] + [NEW] * 4 + [(410, None)],
        monkeypatch, vhost={"front_controller": "htaccess-keyed-address"})
    p._graceful("shape")
    with pytest.raises(AssertionError, match="never finished"):
        p.settle()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
