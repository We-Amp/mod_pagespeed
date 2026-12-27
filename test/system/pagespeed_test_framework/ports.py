# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""A port for a server that a test starts itself.

A port that is looked up and let go again can be taken before the server binds
it: by another test, or by the local end of any outgoing connection.
reserve_port() keeps it bound, without listening, so the system gives it to
nobody else. A server can bind it all the same when it sets SO_REUSEADDR
itself, as nginx, Apache and Envoy do. A server that does not set it fails
with "Address already in use": start that one again on another port instead.
"""

import collections
import socket
import sys

# More than one test uses at the same time. The oldest reservations end when
# there are more, so that a long run does not collect open sockets.
_KEPT = 64
_reserved = collections.deque()


def reserve_port() -> int:
    """A TCP port (IPv4) for a server that sets SO_REUSEADDR.

    For Linux. On macOS it works for a server on 127.0.0.1, but not for one on
    all addresses.
    """
    # There the option lets two servers listen on one port.
    assert sys.platform != "win32", "reserve_port() cannot reserve a port on Windows"
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    # All addresses: the port is then free on each of them, whichever one the
    # server uses.
    s.bind(("", 0))
    _reserved.append(s)
    if len(_reserved) > _KEPT:
        _reserved.popleft().close()
    return s.getsockname()[1]
