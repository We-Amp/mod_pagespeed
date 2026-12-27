#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for pagespeed/system/pathological_server.py, the remote
configuration helper the Apache lane runs, without a web server.

Clients that give up on a deliberately slow answer (/timeout) and hang up
must not leave their sockets open in the helper: every graceful restart of
the server under test fetches /timeout once per child, and a helper that
keeps those sockets runs out of descriptors and stops answering.

Run with: python -m pytest -v test_pathological_server.py
"""

import importlib.util
import os
import socket
import subprocess
import sys
import time

import pytest

_SERVER = os.path.join(
    os.path.dirname(os.path.abspath(__file__)),
    "..", "..", "..", "pagespeed", "system", "pathological_server.py")

# Low enough that the old behaviour (every abandoned socket kept) runs out
# well within the requests below; set as the hard limit too, so raising the
# soft limit at startup cannot hide a leak.
_FD_LIMIT = 64
_ABANDONED_REQUESTS = 4 * _FD_LIMIT


def _free_port():
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _limit_fds():
    import resource  # pylint: disable=g-import-not-at-top
    resource.setrlimit(resource.RLIMIT_NOFILE, (_FD_LIMIT, _FD_LIMIT))


def _get(port, path, timeout_s=5):
    with socket.create_connection(("127.0.0.1", port), timeout=timeout_s) as s:
        s.sendall(("GET %s HTTP/1.1\r\nHost: x\r\n\r\n" % path).encode())
        data = b""
        while True:
            chunk = s.recv(4096)
            if not chunk:
                return data
            data += chunk


@pytest.fixture
def server(tmp_path):
    if sys.platform == "win32":
        pytest.skip("needs the resource module")
    # The helper does not set SO_REUSEADDR, so its port cannot be reserved. It
    # ends when another program took the port first: then it gets a new one.
    log = tmp_path / "stderr.txt"
    for _ in range(5):
        port = _free_port()
        with open(log, "wb") as err:
            proc = subprocess.Popen(
                [sys.executable, _SERVER, str(port)],
                stdout=subprocess.DEVNULL, stderr=err,
                preexec_fn=_limit_fds)
        try:
            if not _started(proc, port, log):
                continue
            yield proc, port
            return
        finally:
            proc.kill()
            proc.wait()
    pytest.fail("pathological_server.py found its port in use five times")


def _started(proc, port, log):
    """Whether the helper serves; False when its port was in use."""
    deadline = time.time() + 10
    while True:
        if proc.poll() is not None:
            error = log.read_text(errors="replace")
            if "Address already in use" in error:
                return False
            pytest.fail("pathological_server.py did not start: " + error)
        try:
            _get(port, "/standard")
            return True
        except OSError:
            if time.time() > deadline:
                pytest.fail("pathological_server.py did not start")
            time.sleep(0.05)


def test_abandoned_slow_requests_do_not_leak_sockets(server):
    proc, port = server
    for _ in range(_ABANDONED_REQUESTS):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                s.sendall(b"GET /timeout HTTP/1.1\r\nHost: x\r\n\r\n")
        except OSError:
            # Most likely the helper exited; the checks below tell.
            break
        time.sleep(0.01)
    # Give the helper up to 10s to see the last hang-ups (needs /proc).
    fd_dir = "/proc/%d/fd" % proc.pid
    deadline = time.time() + 10
    while (proc.poll() is None and os.path.isdir(fd_dir)
           and time.time() < deadline
           and len(os.listdir(fd_dir)) >= _FD_LIMIT // 2):
        time.sleep(0.1)
    assert proc.poll() is None, "the helper exited"
    assert b"EnableFilters" in _get(port, "/standard")
    if os.path.isdir(fd_dir):
        assert len(os.listdir(fd_dir)) < _FD_LIMIT // 2


def _load_helper():
    spec = importlib.util.spec_from_file_location("pathological_server", _SERVER)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_second_request_at_the_end_of_a_wait():
    """A second request that arrives as a delayed answer is due is ignored.

    Driven step by step, without the event loop, to hit the one ordering
    that matters: the wait's timer has run, and the socket was already
    reported readable in the same pass.
    """
    helper = _load_helper()
    ps = helper.PathologicalServer("127.0.0.1", 0, dict(helper._responses))
    ps._log = lambda _: None
    server_side, client = socket.socketpair()
    try:
        ps._read_list.append(server_side)
        client.sendall(b"GET /slightly-slow HTTP/1.1\r\nHost: x\r\n\r\n")
        ps._handle_reading(server_side)
        assert len(ps._timer_list) == 1  # The answer waits.
        _, resume_writing = ps._timer_list.pop()
        resume_writing()  # The wait is over.
        client.sendall(b"GET /standard HTTP/1.1\r\nHost: x\r\n\r\n")
        ps._handle_reading(server_side)  # Readable in the same pass.
        ps._handle_writing(server_side)
        client.settimeout(5)
        data = b""
        while True:
            chunk = client.recv(4096)
            if not chunk:
                break
            data += chunk
    finally:
        client.close()
        server_side.close()
    assert data.startswith(b"HTTP/1.1 200 OK"), data[:200]
    assert data.count(b"HTTP/1.1") == 1, data[:400]


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
