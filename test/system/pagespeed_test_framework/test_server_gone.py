#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""server_gone.py against small servers of its own; needs no web server."""

import os
import pathlib
import signal
import socket
import subprocess
import sys
import time

import pytest

from pagespeed_test_framework import server_gone
from pagespeed_test_framework.pytest_main import run_pytest

pytestmark = pytest.mark.skipif(
    not os.path.exists("/proc/net/tcp"), reason="reads /proc"
)

# Listens on a port and stops this long after a SIGTERM. With `heir`, it leaves
# a process behind that has the listening socket and ends that much later.
SERVER = """
import signal, socket, subprocess, sys, time
port, linger, heir = int(sys.argv[1]), float(sys.argv[2]), float(sys.argv[3])
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", port))
s.listen()
def stop(*_):
    if heir:
        subprocess.Popen(["sleep", str(heir)], pass_fds=[s.fileno()], stdout=subprocess.DEVNULL)
    time.sleep(linger)
    sys.exit(0)
signal.signal(signal.SIGTERM, stop)
print(s.getsockname()[1], flush=True)
while True:
    signal.pause()
"""


@pytest.fixture
def start():
    servers = []

    def start(port=0, linger=0.0, heir=0.0):
        server = subprocess.Popen(
            [sys.executable, "-c", SERVER, str(port), str(linger), str(heir)],
            stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        servers.append(server)
        server.port = int(server.stdout.readline() or 0)
        return server

    yield start
    for server in servers:
        if server.poll() is None:
            server.kill()
        server.communicate()


@pytest.mark.parametrize("times", [{"linger": 1.5}, {"heir": 1.5}],
                         ids=["slow to end", "its socket was inherited"])
def test_the_next_server_gets_the_port(start, times):
    old = start(**times)
    server = server_gone.RunningServer([old.pid])
    assert server.ports == [old.port]

    began = time.monotonic()
    old.send_signal(signal.SIGTERM)
    server.wait_until_gone(30)

    assert time.monotonic() - began > 1.0
    assert start(port=old.port).port == old.port


@pytest.mark.parametrize("times, left", [
    ({"linger": 20}, "process {pid}, the old socket on port {port}"),
    ({"heir": 3}, "the old socket on port {port}"),
], ids=["process and socket", "only the socket"])
def test_says_what_is_left(start, times, left):
    old = start(**times)
    server = server_gone.RunningServer([old.pid])
    old.send_signal(signal.SIGTERM)
    if "heir" in times:
        old.wait(30)
    with pytest.raises(server_gone.ServerStillThere) as e:
        server.wait_until_gone(0.5)
    assert str(e.value).endswith("told to stop: " + left.format(pid=old.pid, port=old.port))


def test_another_server_on_the_port_is_not_the_old_one(start):
    old = start()
    server = server_gone.RunningServer([old.pid])
    old.send_signal(signal.SIGTERM)
    old.wait(30)
    start(port=old.port)
    server.wait_until_gone(0.5)


def test_a_server_that_does_not_run_is_gone(tmp_path):
    server_gone.RunningServer.of_pid_file(str(tmp_path / "none.pid")).wait_until_gone(0)
    ended = subprocess.Popen(["true"])
    ended.wait()
    (tmp_path / "old.pid").write_text(f"{ended.pid}\n")
    server_gone.RunningServer.of_pid_file(str(tmp_path / "old.pid")).wait_until_gone(0)


def test_as_a_command(start, tmp_path):
    old = start(linger=1.5)
    pid_file = tmp_path / "server.pid"
    pid_file.write_text(str(old.pid))
    script = str(pathlib.Path(server_gone.__file__))
    r = subprocess.run([sys.executable, script, str(pid_file), "--", "kill", str(old.pid)],
                       capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stderr
    with socket.socket() as s:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        s.bind(("127.0.0.1", old.port))
    assert subprocess.run([sys.executable, script, str(pid_file)],
                          capture_output=True, timeout=60).returncode == 2


if __name__ == "__main__":
    run_pytest([__file__, "-v"])
