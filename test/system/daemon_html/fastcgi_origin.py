#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A minimal FastCGI responder for the HTML cache live conformance lanes.

It stands in for a PHP-FPM pool behind a web server's FastCGI gateway
(nginx `fastcgi_pass`, Apache `SetHandler "proxy:fcgi://..."`): each
FastCGI request is forwarded, as one HTTP/1.1 request, to a running HTTP
origin (the adversarial origin, adversarial_origin.py), and the origin's
answer goes back as the FastCGI response. The front-controller scripts
(/fc/index.php and its siblings) live in that origin, so the request counts
stay in one place.

Run:   python3 -I fastcgi_origin.py --port 9000 --origin 127.0.0.1:8099
       (prints "listening <port>" once bound; --port 0 picks a free port)
Embed: server = make_server("127.0.0.1", 0, "127.0.0.1", origin_port)
       server, thread = serve_in_thread("127.0.0.1", 0, "127.0.0.1",
                                        origin_port)

The forwarded request
---------------------
    method      REQUEST_METHOD
    path        SCRIPT_NAME, plus "?" QUERY_STRING when that is not empty
    headers     every HTTP_<NAME> param as the header <Name> (underscores to
                dashes), CONTENT_TYPE and CONTENT_LENGTH as Content-Type and
                Content-Length, and
                  X-FC-Request-URI: <REQUEST_URI>   (when the param is set)
                  X-FC-Path-Info:   <PATH_INFO>     (when the param is set)
    body        the FCGI_STDIN stream

The origin's status goes out as a "Status:" line, then its header lines in
order (hop-by-hop lines left out) and its body, as FCGI_STDOUT, then
FCGI_END_REQUEST. Only the RESPONDER role is served; a connection carries one
request at a time (no multiplexing), several in turn with FCGI_KEEP_CONN.
Standard library only.
"""

import argparse
import http.client
import socket
import socketserver
import struct
import sys
import threading

FCGI_VERSION = 1
FCGI_BEGIN_REQUEST = 1
FCGI_ABORT_REQUEST = 2
FCGI_END_REQUEST = 3
FCGI_PARAMS = 4
FCGI_STDIN = 5
FCGI_STDOUT = 6
FCGI_GET_VALUES = 9
FCGI_GET_VALUES_RESULT = 10
FCGI_UNKNOWN_TYPE = 11
FCGI_RESPONDER = 1
FCGI_KEEP_CONN = 1
FCGI_REQUEST_COMPLETE = 0
FCGI_UNKNOWN_ROLE = 3

HEADER = struct.Struct("!BBHHBx")
# The lines a gateway answers for itself (RFC 3875 6.3; hop-by-hop).
HOP_BY_HOP = frozenset(["connection", "keep-alive", "transfer-encoding",
                        "te", "trailer", "upgrade", "proxy-connection"])
MAX_CONTENT = 65535


def _read_exact(sock_file, n):
    data = sock_file.read(n)
    if data is None or len(data) < n:
        raise EOFError
    return data


def read_record(sock_file):
    """(type, request id, content) of the next record."""
    version, rtype, request_id, length, padding = HEADER.unpack(
        _read_exact(sock_file, HEADER.size))
    if version != FCGI_VERSION:
        raise ValueError(f"FastCGI version {version}")
    content = _read_exact(sock_file, length) if length else b""
    if padding:
        _read_exact(sock_file, padding)
    return rtype, request_id, content


def write_record(sock, rtype, request_id, content=b""):
    """Writes `content` as records of `rtype` (several when it is long; an
    empty content writes the stream's end record)."""
    if not content:
        sock.sendall(HEADER.pack(FCGI_VERSION, rtype, request_id, 0, 0))
        return
    for i in range(0, len(content), MAX_CONTENT):
        part = content[i:i + MAX_CONTENT]
        padding = (8 - len(part) % 8) % 8
        sock.sendall(HEADER.pack(FCGI_VERSION, rtype, request_id, len(part),
                                 padding) + part + b"\0" * padding)


def _pair_length(data, i):
    if data[i] < 0x80:
        return data[i], i + 1
    return struct.unpack("!I", data[i:i + 4])[0] & 0x7FFFFFFF, i + 4


def parse_params(data):
    """The name-value pairs of a FCGI_PARAMS stream, in order."""
    out = []
    i = 0
    while i < len(data):
        name_len, i = _pair_length(data, i)
        value_len, i = _pair_length(data, i)
        name = data[i:i + name_len]
        i += name_len
        value = data[i:i + value_len]
        i += value_len
        out.append((name.decode("latin-1"), value.decode("latin-1")))
    return out


def encode_params(pairs):
    """The FCGI_PARAMS encoding of `pairs` (for this module's test)."""
    out = bytearray()
    for name, value in pairs:
        for part in (name, value):
            n = len(part.encode("latin-1"))
            out += bytes([n]) if n < 0x80 else struct.pack("!I", n | 0x80000000)
        out += name.encode("latin-1") + value.encode("latin-1")
    return bytes(out)


def origin_request(params):
    """(method, target, header lines) of the HTTP request a FastCGI request
    with `params` becomes."""
    p = dict(params)
    method = p.get("REQUEST_METHOD", "GET")
    target = p.get("SCRIPT_NAME", "") or "/"
    if p.get("QUERY_STRING"):
        target += "?" + p["QUERY_STRING"]
    headers = []
    for name, value in params:
        if name.startswith("HTTP_"):
            headers.append(("-".join(w.capitalize() for w in
                                     name[len("HTTP_"):].split("_")), value))
        elif name == "CONTENT_TYPE" and value:
            headers.append(("Content-Type", value))
    if "REQUEST_URI" in p:
        headers.append(("X-FC-Request-URI", p["REQUEST_URI"]))
    if "PATH_INFO" in p:
        headers.append(("X-FC-Path-Info", p["PATH_INFO"]))
    return method, target, headers


class _Handler(socketserver.StreamRequestHandler):
    def handle(self):
        try:
            while self._one_request():
                pass
        except (EOFError, ConnectionError, ValueError, OSError):
            pass

    def _one_request(self):
        """Serves one request; whether the connection stays open."""
        request_id = None
        keep = False
        params = bytearray()
        stdin = bytearray()
        params_done = stdin_done = False
        while not (params_done and stdin_done):
            rtype, rid, content = read_record(self.rfile)
            if rtype == FCGI_GET_VALUES:
                write_record(self.connection, FCGI_GET_VALUES_RESULT, 0,
                             encode_params([("FCGI_MPXS_CONNS", "0")]))
                continue
            if rtype == FCGI_BEGIN_REQUEST:
                role, flags = struct.unpack("!HB", content[:3])
                request_id = rid
                keep = bool(flags & FCGI_KEEP_CONN)
                if role != FCGI_RESPONDER:
                    write_record(self.connection, FCGI_END_REQUEST, rid,
                                 struct.pack("!IB3x", 0, FCGI_UNKNOWN_ROLE))
                    return keep
                continue
            if rid != request_id:
                continue
            if rtype == FCGI_ABORT_REQUEST:
                write_record(self.connection, FCGI_END_REQUEST, rid,
                             struct.pack("!IB3x", 0, FCGI_REQUEST_COMPLETE))
                return keep
            if rtype == FCGI_PARAMS:
                if content:
                    params += content
                else:
                    params_done = True
            elif rtype == FCGI_STDIN:
                if content:
                    stdin += content
                else:
                    stdin_done = True
            else:
                write_record(self.connection, FCGI_UNKNOWN_TYPE, 0,
                             bytes([rtype]) + b"\0" * 7)
        self._answer(request_id, parse_params(bytes(params)), bytes(stdin))
        return keep

    def _answer(self, request_id, params, body):
        method, target, headers = origin_request(params)
        try:
            conn = http.client.HTTPConnection(*self.server.origin, timeout=60)
            conn.putrequest(method, target, skip_host=True,
                            skip_accept_encoding=True)
            if not any(n.lower() == "host" for n, _ in headers):
                conn.putheader("Host", "%s:%d" % self.server.origin)
            for name, value in headers:
                conn.putheader(name, value)
            if body or method not in ("GET", "HEAD"):
                conn.putheader("Content-Length", str(len(body)))
            conn.endheaders(body or None)
            resp = conn.getresponse()
            data = resp.read()
            status = f"{resp.status} {resp.reason}"
            lines = [(n, v) for n, v in resp.getheaders()
                     if n.lower() not in HOP_BY_HOP]
            conn.close()
        except (OSError, http.client.HTTPException) as e:
            status = "502 Bad Gateway"
            lines = [("Content-Type", "text/plain")]
            data = f"origin unreachable: {e.__class__.__name__}\n".encode()
        head = f"Status: {status}\r\n" + "".join(
            f"{n}: {v}\r\n" for n, v in lines) + "\r\n"
        write_record(self.connection, FCGI_STDOUT, request_id,
                     head.encode("latin-1") + data)
        write_record(self.connection, FCGI_STDOUT, request_id)
        write_record(self.connection, FCGI_END_REQUEST, request_id,
                     struct.pack("!IB3x", 0, FCGI_REQUEST_COMPLETE))


class FastCgiServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, address, origin):
        self.origin = origin
        super().__init__(address, _Handler)


def make_server(host, port, origin_host, origin_port):
    """A bound responder (not yet serving) that forwards to the origin."""
    return FastCgiServer((host, port), (origin_host, int(origin_port)))


def serve_in_thread(host, port, origin_host, origin_port):
    """A responder serving on a daemon thread: (server, thread)."""
    server = make_server(host, port, origin_host, origin_port)
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    return server, thread


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=9000)
    parser.add_argument("--origin", required=True, help="host:port")
    args = parser.parse_args(argv)
    origin_host, _, origin_port = args.origin.rpartition(":")
    server = make_server(args.host, args.port, origin_host or "127.0.0.1",
                         int(origin_port))
    print(f"listening {server.server_address[1]}", flush=True)
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
