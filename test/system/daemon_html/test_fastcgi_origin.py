#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Self-test of the FastCGI responder: a FastCGI client (this test) asks it
for the adversarial origin's front-controller scripts, and the answers carry
the method, path, query, headers and client path the request had."""

import os
import socket
import struct
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import adversarial_origin as ao  # noqa: E402
import fastcgi_origin as fo  # noqa: E402


def fcgi_request(port, params, body=b"", keep=False, sock=None, rid=1):
    """Sends one FastCGI request; (status line, header lines, body, the
    socket when kept open)."""
    s = sock or socket.create_connection(("127.0.0.1", port), timeout=10)
    s.sendall(fo.HEADER.pack(fo.FCGI_VERSION, fo.FCGI_BEGIN_REQUEST, rid, 8,
                             0) + struct.pack("!HB5x", fo.FCGI_RESPONDER,
                                              fo.FCGI_KEEP_CONN if keep else 0))
    fo.write_record(s, fo.FCGI_PARAMS, rid, fo.encode_params(params))
    fo.write_record(s, fo.FCGI_PARAMS, rid)
    if body:
        fo.write_record(s, fo.FCGI_STDIN, rid, body)
    fo.write_record(s, fo.FCGI_STDIN, rid)
    f = s.makefile("rb")
    out = bytearray()
    while True:
        rtype, got, content = fo.read_record(f)
        assert got == rid
        if rtype == fo.FCGI_STDOUT:
            out += content
        elif rtype == fo.FCGI_END_REQUEST:
            break
    head, _, data = bytes(out).partition(b"\r\n\r\n")
    lines = head.decode("latin-1").split("\r\n")
    headers = [tuple(x.split(": ", 1)) for x in lines]
    status = dict(headers)["Status"]
    if not keep:
        s.close()
        s = None
    return status, headers, data, s


def params_for(method, script, uri, query="", extra=()):
    return [("REQUEST_METHOD", method), ("SCRIPT_NAME", script),
            ("QUERY_STRING", query), ("REQUEST_URI", uri),
            ("HTTP_HOST", "www.example.test"),
            ("HTTP_USER_AGENT", "lane-test")] + list(extra)


class FastCgiOriginTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.origin = ao.make_server(0, "127.0.0.1")
        import threading
        threading.Thread(target=cls.origin.serve_forever, daemon=True).start()
        cls.fcgi, _ = fo.serve_in_thread(
            "127.0.0.1", 0, "127.0.0.1", cls.origin.server_address[1])
        cls.port = cls.fcgi.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.fcgi.shutdown()
        cls.origin.shutdown()

    def test_get_names_target_and_client_path(self):
        status, headers, body, _ = fcgi_request(
            self.port, params_for("GET", "/fc/index.php", "/blog/post/",
                                  extra=[("PATH_INFO", "/x")]))
        self.assertTrue(status.startswith("200"))
        text = body.decode()
        self.assertIn("fc-target:index:fc-target", text)
        self.assertIn("fc-uri:/blog/post/:fc-uri", text)
        self.assertIn("fc-path-info:/x:fc-path-info", text)
        token, cred = ao.parse_markers(text)
        self.assertIsNotNone(token)
        self.assertEqual(cred, ao.ANONYMOUS_CRED_HASH)
        self.assertIn(("Cache-Control", "max-age=300"), headers)

    def test_other_target(self):
        _, _, body, _ = fcgi_request(
            self.port, params_for("GET", "/fc/alt.php", "/blog/post/"))
        self.assertIn(b"fc-target:alt:fc-target", body)

    def test_post_answers_303_to_client_path(self):
        status, headers, _, _ = fcgi_request(
            self.port, params_for("POST", "/fc/index.php", "/blog/post/",
                                  extra=[("CONTENT_TYPE", "text/plain"),
                                         ("CONTENT_LENGTH", "3")]),
            body=b"a=b")
        self.assertTrue(status.startswith("303"))
        self.assertIn(("Location", "/blog/post/"), headers)

    def test_credentials_reach_the_origin(self):
        _, _, body, _ = fcgi_request(
            self.port, params_for("GET", "/fc/index.php", "/p",
                                  extra=[("HTTP_COOKIE", "sid=alpha")]))
        _, cred = ao.parse_markers(body.decode())
        self.assertEqual(cred, ao.credential_hash("sid=alpha", None, None))

    def test_keep_conn_serves_requests_in_turn(self):
        _, _, b1, s = fcgi_request(
            self.port, params_for("GET", "/fc/index.php", "/a"), keep=True)
        _, _, b2, s = fcgi_request(
            self.port, params_for("GET", "/fc/bot.php", "/b"), keep=True,
            sock=s, rid=2)
        s.close()
        self.assertIn(b"fc-target:index:fc-target", b1)
        self.assertIn(b"fc-target:bot:fc-target", b2)

    def test_origin_request_mapping(self):
        method, target, headers = fo.origin_request(
            params_for("GET", "/fc/index.php", "/n/1", query="q=/n/1&"))
        self.assertEqual((method, target), ("GET", "/fc/index.php?q=/n/1&"))
        self.assertIn(("X-FC-Request-URI", "/n/1"), headers)
        self.assertNotIn("X-FC-Path-Info", dict(headers))
        self.assertIn(("User-Agent", "lane-test"), headers)

    def test_params_round_trip_long_values(self):
        pairs = [("A", "x" * 200), ("B" * 130, "")]
        self.assertEqual(fo.parse_params(fo.encode_params(pairs)), pairs)


if __name__ == "__main__":
    unittest.main()
