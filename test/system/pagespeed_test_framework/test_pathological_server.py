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
def server():
    if sys.platform == "win32":
        pytest.skip("needs the resource module")
    port = _free_port()
    proc = subprocess.Popen(
        [sys.executable, _SERVER, str(port)],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        preexec_fn=_limit_fds)
    try:
        deadline = time.time() + 10
        while True:
            try:
                _get(port, "/standard")
                break
            except OSError:
                if proc.poll() is not None or time.time() > deadline:
                    pytest.fail("pathological_server.py did not start")
                time.sleep(0.05)
        yield proc, port
    finally:
        proc.kill()
        proc.wait()


def test_abandoned_slow_requests_do_not_leak_sockets(server):
    proc, port = server
    for _ in range(_ABANDONED_REQUESTS):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=5) as s:
                s.sendall(b"GET /timeout HTTP/1.1\r\nHost: x\r\n\r\n")
        except OSError:
            break  # The helper stopped accepting; the checks below fail.
        time.sleep(0.01)
    time.sleep(0.5)  # Let the helper see the last hang-ups.
    assert proc.poll() is None, "the helper exited"
    assert b"EnableFilters" in _get(port, "/standard")
    fd_dir = "/proc/%d/fd" % proc.pid
    if os.path.isdir(fd_dir):
        assert len(os.listdir(fd_dir)) < _FD_LIMIT // 2


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
