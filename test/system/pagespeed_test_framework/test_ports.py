#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""ports.py against small servers of its own; needs no web server."""

import socket

import pytest

from pagespeed_test_framework import ports


def _listen(port, reuse):
    server = socket.socket()
    try:
        server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, reuse)
        server.bind(("127.0.0.1", port))
        server.listen(5)
    except OSError:
        server.close()
        raise
    return server


def test_a_server_that_sets_the_option_can_use_the_port():
    port = ports.reserve_port()
    for _ in range(2):  # A server that is started again too.
        with _listen(port, 1):
            socket.create_connection(("127.0.0.1", port), 5).close()


def test_nothing_answers_before_the_server_listens():
    with pytest.raises(OSError):  # Linux refuses, macOS lets it time out.
        socket.create_connection(("127.0.0.1", ports.reserve_port()), 1)


def test_nobody_else_gets_the_port():
    port = ports.reserve_port()
    with pytest.raises(OSError):
        _listen(port, 0)


def test_ports_differ_and_old_reservations_end():
    kept = [ports.reserve_port() for _ in range(ports._KEPT)]
    assert len(set(kept)) == len(kept)
    ports.reserve_port()
    assert len(ports._reserved) == ports._KEPT
    assert kept[0] not in [s.getsockname()[1] for s in ports._reserved]


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
