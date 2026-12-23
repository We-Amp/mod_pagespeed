# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Waits until a server that was told to stop is gone.

`apache2ctl stop` and `nginx -s stop` send a signal and return at once. A
server that is started before the old one has ended finds its port in use
("Address already in use") or the old process ("already running"), and then no
server is left for the tests that follow. A fixed sleep hides that until the
machine is busy.

Gone means: the processes have ended, and nobody holds the sockets they
listened on. A process that outlives them can have inherited one.

    server = RunningServer.of_pid_file("/var/run/apache2/apache2.pid")
    ...  # tell it to stop
    server.wait_until_gone()

For shell scripts, with the command that stops the server after the `--`:

    python3 server_gone.py <pid file> -- apache2ctl stop

Linux only: it reads /proc, with `sudo -n` where this user may not.
"""

import os
import re
import subprocess
import sys
import time
from typing import Dict, Iterable, List, Optional, Set

# Apache gives its children about ten seconds before it kills them. The rest is
# room for a busy machine.
GONE_S = 60.0


class ServerStillThere(AssertionError):
    """The server was not gone in time."""


def _start_time(pid: int) -> Optional[str]:
    """What tells this process from a later one with its number; None once it
    has ended, also when nobody has asked for its exit status yet."""
    try:
        with open(f"/proc/{pid}/stat") as f:
            fields = f.read().rsplit(")", 1)[1].split()
    except OSError:
        return None
    return None if fields[0] in "ZX" else fields[19]


def _sockets_of(pid: int) -> Set[str]:
    """The inodes of the sockets this process has open."""
    folder = f"/proc/{pid}/fd"
    links = []
    try:
        for name in os.listdir(folder):
            try:
                links.append(os.readlink(f"{folder}/{name}"))
            except FileNotFoundError:  # closed meanwhile
                pass
    except FileNotFoundError:
        return set()
    except PermissionError:
        links = subprocess.run(
            ["sudo", "-n", "find", folder, "-lname", "socket:*", "-printf", "%l\n"],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True, timeout=60,
        ).stdout.split()
    return {m.group(1) for m in (re.match(r"socket:\[(\d+)\]", s) for s in links) if m}


def _listening() -> Dict[str, int]:
    """inode -> port, of every TCP socket that listens."""
    found = {}
    for table in ("/proc/net/tcp", "/proc/net/tcp6"):
        try:
            with open(table) as f:
                rows = [line.split() for line in f.readlines()[1:]]
        except FileNotFoundError:  # no IPv6
            continue
        for row in rows:
            if row[3] == "0A":
                found[row[9]] = int(row[1].rsplit(":", 1)[1], 16)
    return found


class RunningServer:
    """The processes of a server and the sockets it listens on, as they are now.

    Make it before the server is told to stop.
    """

    def __init__(self, pids: Iterable[int]) -> None:
        started = {pid: _start_time(pid) for pid in pids}
        self.processes = {pid: start for pid, start in started.items() if start}
        own: Set[str] = set()
        for pid in self.processes:
            own |= _sockets_of(pid)
        self.sockets = {i: port for i, port in _listening().items() if i in own}

    @classmethod
    def of_pid_file(cls, path: str) -> "RunningServer":
        """The server whose main process the file names, or none at all."""
        try:
            with open(path) as f:
                text = f.read().strip()
        except FileNotFoundError:
            text = ""
        return cls([int(text)] if text.isdigit() else [])

    @property
    def ports(self) -> List[int]:
        return sorted(set(self.sockets.values()))

    def _left(self) -> List[str]:
        left = [f"process {pid}" for pid, start in sorted(self.processes.items())
                if _start_time(pid) == start]
        still = _listening()
        held = {port for i, port in self.sockets.items() if i in still}
        return left + [f"the old socket on port {port}" for port in sorted(held)]

    def wait_until_gone(self, timeout: float = GONE_S) -> None:
        deadline = time.monotonic() + timeout
        while left := self._left():
            if time.monotonic() > deadline:
                raise ServerStillThere(
                    f"the old server is still there {timeout:g} s after it was told to stop: "
                    + ", ".join(left))
            time.sleep(0.05)


def main(argv: List[str]) -> int:
    if len(argv) < 3 or argv[1] != "--":
        print("usage: server_gone.py <pid file> -- <command that stops the server>",
              file=sys.stderr)
        return 2
    server = RunningServer.of_pid_file(argv[0])
    # The command fails when no server runs, which is fine here.
    subprocess.run(argv[2:], check=False)
    try:
        server.wait_until_gone()
    except ServerStillThere as e:
        print(f"ERROR: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
