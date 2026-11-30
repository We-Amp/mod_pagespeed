# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The adversarial origin as a live lane (or a probe) drives it.

test/system/daemon_html/adversarial_origin.py is the app. This module gives a
provider what it needs around it:

  * AdversarialOrigin: the app started in this process, with a log of the
    header lines of every request it received (the provider's
    origin_requests()) and the endpoint knobs (a forced status for a path,
    the release of held /slow requests, the request counts);
  * AdversarialOriginClient: the same knobs over the app's /_control/
    endpoints, for an app running elsewhere (a probe against a deployed
    copy), with the request total as its origin_requests() count;
  * apache_origin(): the three origin kinds an Apache lane puts in front of
    the app: a static document root with the two static pages, a CGI shim
    that forwards to the running app, and mod_proxy_http.

The control endpoints are unauthenticated: they are for a test origin only.
"""

import http.client
import importlib.util
import json
import os
import shutil
import stat
import sys
import threading
import urllib.parse
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

HeaderLines = List[Tuple[str, str]]

DAEMON_HTML_DIR = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "daemon_html")
APP_PATH = os.path.join(DAEMON_HTML_DIR, "adversarial_origin.py")
STATIC_DIR = os.path.join(DAEMON_HTML_DIR, "static")
FASTCGI_PATH = os.path.join(DAEMON_HTML_DIR, "fastcgi_origin.py")

# The origin kinds of the live rows (`origin.kind`).
ORIGIN_KINDS = ("static", "cgi", "proxy")

# The server's own paths an origin kind leaves to the server, never to the
# app.
SERVER_PATHS = ("/pagespeed_admin", "/pagespeed_global_admin",
                "/pagespeed_statistics", "/pagespeed_global_statistics",
                "/mod_pagespeed_statistics", "/mod_pagespeed_message")

_APP = None


def app():
    """The adversarial origin module (loaded from its file, so it imports the
    same way under bazel and from a source tree)."""
    global _APP
    if _APP is None:
        try:
            import adversarial_origin as module  # bazel: the py_library
        except ImportError:
            spec = importlib.util.spec_from_file_location("adversarial_origin", APP_PATH)
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
        _APP = module
    return _APP


_FASTCGI = None


def fastcgi():
    """The FastCGI responder module (fastcgi_origin.py), loaded as app() is:
    a lane puts it behind its server's FastCGI gateway, forwarding to the
    app."""
    global _FASTCGI
    if _FASTCGI is None:
        try:
            import fastcgi_origin as module  # bazel: the py_library
        except ImportError:
            spec = importlib.util.spec_from_file_location("fastcgi_origin", FASTCGI_PATH)
            module = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(module)
        _FASTCGI = module
    return _FASTCGI


class AdversarialOrigin:
    """The app, serving from a thread of this process."""

    def __init__(self, port: int = 0, bind: str = "127.0.0.1", **kwargs) -> None:
        mod = app()
        log: List[Tuple[str, str, HeaderLines]] = []
        lock = threading.Lock()

        class _Recording(mod.AdversarialHandler):
            def parse_request(self):  # noqa: N802 (http.server's name)
                ok = super().parse_request()
                if ok and not self.path.startswith("/_control/"):
                    with lock:
                        log.append((self.command, self.path,
                                    [(n, v) for n, v in self.headers.items()]))
                return ok

        self._log = log
        self._lock = lock
        self.server = mod.make_server(port, bind, **kwargs)
        self.server.RequestHandlerClass = _Recording
        self.address, self.port = self.server.server_address[:2]
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self._thread.start()

    @property
    def state(self):
        return self.server.state

    def stop(self) -> None:
        self.server.shutdown()
        self.server.server_close()

    # ---- what the origin saw

    def requests(self) -> List[HeaderLines]:
        """The header lines of every request (control endpoints left out)
        since the last reset, in arrival order."""
        with self._lock:
            return [list(h) for _, _, h in self._log]

    def request_lines(self) -> List[Tuple[str, str]]:
        """(method, target) of the same requests."""
        with self._lock:
            return [(m, p) for m, p, _ in self._log]

    def counts(self) -> Dict[str, int]:
        with self.state.lock:
            return dict(self.state.counts)

    def waiting(self, path: str = "/slow") -> int:
        with self.state.lock:
            return self.state.waiting.get(path, 0)

    # ---- the endpoint knobs

    def reset(self) -> None:
        """Clears the counts, the forced statuses, the log and lets every
        held request go."""
        self.state.reset()
        with self._lock:
            del self._log[:]

    def fail(self, path: str, status: int) -> None:
        """GET `path` answers `status` from now on; 0 clears it."""
        if not path.startswith("/") or not (status == 0 or 100 <= status <= 599):
            raise ValueError(f"fail {path!r} {status}")
        with self.state.lock:
            if status:
                self.state.failures[path] = status
            else:
                self.state.failures.pop(path, None)

    def release_slow(self, sticky: bool = False) -> None:
        """Releases every held /slow request; `sticky` answers later ones at
        once, until the next reset."""
        self.state.release("/slow", sticky)


class AdversarialOriginClient:
    """The knobs of an app running elsewhere, over its control endpoints."""

    def __init__(self, host: str, port: int, timeout_s: float = 30) -> None:
        self.host, self.port, self.timeout_s = host, port, timeout_s

    def _call(self, method: str, path: str, query: Optional[dict] = None) -> dict:
        target = path + ("?" + urllib.parse.urlencode(query) if query else "")
        c = http.client.HTTPConnection(self.host, self.port, timeout=self.timeout_s)
        try:
            c.request(method, target, body=b"" if method == "POST" else None,
                      headers={"Host": self.host})
            r = c.getresponse()
            data = r.read()
        finally:
            c.close()
        if r.status != 200:
            raise RuntimeError(f"{method} {target}: {r.status} {data[:200]!r}")
        return json.loads(data)

    def counts(self) -> Dict[str, int]:
        return self._call("GET", "/_control/requests")

    def request_total(self) -> int:
        """Every request the app answered since the last reset."""
        return sum(self.counts().values())

    def origin_requests(self) -> List[HeaderLines]:
        """One entry per request the app answered since the last reset, as
        a provider's origin_requests() returns them; the app does not report
        header lines over its control endpoints, so each entry is empty.
        The ops count these entries and never read their lines."""
        return [[] for _ in range(self.request_total())]

    def waiting(self, path: str = "/slow") -> int:
        return int(self._call("GET", "/_control/waiting", {"path": path})["waiting"])

    def reset(self) -> None:
        self._call("POST", "/_control/reset")

    def fail(self, path: str, status: int) -> None:
        self._call("POST", "/_control/fail", {"path": path, "status": status})

    def release_slow(self, sticky: bool = False) -> None:
        q = {"path": "/slow"}
        if sticky:
            q["sticky"] = "1"
        self._call("POST", "/_control/release", q)


# ---------------------------------------------------------------------------
# The Apache origin kinds


@dataclass
class ApacheOrigin:
    """What an Apache virtual host needs for one origin kind."""

    kind: str
    # Directives for inside the <VirtualHost>, in order.
    directives: List[str]
    # The document root (static kind) or the shim's directory (cgi kind);
    # None for proxy.
    root: Optional[str] = None
    # Apache modules the kind needs loaded.
    modules: Tuple[str, ...] = ()
    # The static kind never reaches the app: the virtual host logs each
    # request it serves from the document root here (read_static_requests).
    request_log: Optional[str] = None


CGI_SHIM = '''#!{python}
# The CGI origin kind: forwards one CGI request to the adversarial origin
# at {host}:{port} and writes its answer as CGI output.
import http.client
import os
import sys

HOP = {{"connection", "keep-alive", "transfer-encoding", "te", "trailer",
        "upgrade", "proxy-connection"}}


def main():
    env = os.environ
    method = env.get("REQUEST_METHOD", "GET")
    target = env.get("PATH_INFO") or "/"
    if env.get("QUERY_STRING"):
        target += "?" + env["QUERY_STRING"]
    c = http.client.HTTPConnection({host!r}, {port}, timeout=120)
    c.putrequest(method, target, skip_host=True, skip_accept_encoding=True)
    c.putheader("Host", env.get("HTTP_HOST", "localhost"))
    for key in sorted(env):
        if key.startswith("HTTP_") and key not in ("HTTP_HOST", "HTTP_CONNECTION",
                                                    "HTTP_PROXY"):
            c.putheader(key[5:].replace("_", "-").title(), env[key])
    if env.get("CONTENT_TYPE"):
        c.putheader("Content-Type", env["CONTENT_TYPE"])
    length = int(env.get("CONTENT_LENGTH") or 0)
    body = sys.stdin.buffer.read(length) if length else b""
    if method not in ("GET", "HEAD") or length:
        c.putheader("Content-Length", str(len(body)))
    c.endheaders(body if body else None)
    r = c.getresponse()
    data = r.read()
    out = sys.stdout.buffer
    out.write(b"Status: %d %s\\r\\n" % (r.status, r.reason.encode("latin-1")))
    for name, value in r.getheaders():
        if name.lower() not in HOP:
            out.write(name.encode("latin-1") + b": " + value.encode("latin-1") + b"\\r\\n")
    out.write(b"\\r\\n")
    out.write(data)
    out.flush()


if __name__ == "__main__":
    main()
'''


# A front controller's script (/fc/<name>.php) as a CGI program: forwards
# to the same app path (SCRIPT_NAME, or the FC_SCRIPT environment variable
# when the server sets one, which an internal redirect renames
# REDIRECT_FC_SCRIPT) with the client's path and the path info in
# X-FC-Request-URI and X-FC-Path-Info, as a PHP front controller reads
# REQUEST_URI and PATH_INFO.
FC_CGI_SHIM = CGI_SHIM.replace(
    """    target = env.get("PATH_INFO") or "/"
""",
    """    target = (env.get("FC_SCRIPT") or env.get("REDIRECT_FC_SCRIPT") or
              env.get("SCRIPT_NAME") or "/")
""").replace(
    """    c.putheader("Host", env.get("HTTP_HOST", "localhost"))
""",
    """    c.putheader("Host", env.get("HTTP_HOST", "localhost"))
    if "REQUEST_URI" in env:
        c.putheader("X-FC-Request-URI", env["REQUEST_URI"])
    if "PATH_INFO" in env:
        c.putheader("X-FC-Path-Info", env["PATH_INFO"])
""")
assert FC_CGI_SHIM != CGI_SHIM


def write_fc_cgi_shim(path: str, host: str, port: int,
                      python: str = sys.executable) -> str:
    """Writes a front-controller script (FC_CGI_SHIM) at `path`."""
    with open(path, "w", encoding="utf-8") as f:
        f.write(FC_CGI_SHIM.format(python=python, host=host, port=int(port)))
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return path


def write_cgi_shim(path: str, host: str, port: int, python: str = sys.executable) -> str:
    """Writes the CGI shim that forwards to the app at host:port."""
    with open(path, "w", encoding="utf-8") as f:
        f.write(CGI_SHIM.format(python=python, host=host, port=int(port)))
    os.chmod(path, os.stat(path).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return path


STATIC_LOG_FORMAT = "dhc_static_origin"
# The request note the module leaves on a request it answered from the HTML
# cache's stored page (pagespeed/apache/apache_daemon_html.h): logged as the
# fourth field, "-" for every other request.
SERVED_FROM_CACHE_NOTE = "mod_pagespeed_daemon_html_served"


def read_static_requests(log_path: str, exclude: Sequence[str] = SERVER_PATHS
                         ) -> List[Tuple[str, str, str]]:
    """(method, target, handler) of each request the static kind's virtual
    host answered, in order, the server's own paths and purges left out.
    The handler is Apache's (%R). A provider's origin_requests() for the
    static kind counts the lines whose handler is the one that reads the
    document root; it must show that a page served from the HTML cache is
    told apart there before a differential row can run on this kind."""
    out = []
    try:
        with open(log_path, encoding="latin-1") as f:
            for line in f:
                parts = line.split()
                if len(parts) < 2 or parts[0] == "PURGE":
                    continue
                if any(parts[1] == p or parts[1].startswith(p + "/") or
                       parts[1].startswith(p + "?") for p in exclude):
                    continue
                out.append((parts[0], parts[1], parts[2] if len(parts) > 2 else "-"))
    except OSError:
        pass
    return out


def read_static_origin_requests(log_path: str, exclude: Sequence[str] = SERVER_PATHS
                                ) -> List[Tuple[str, str]]:
    """(method, target) of each request the static kind's document root
    answered: the lines of read_static_requests, less the requests the
    module answered from the HTML cache (its note in the fourth field). A
    provider's origin_requests() for the static kind counts these."""
    out = []
    try:
        with open(log_path, encoding="latin-1") as f:
            lines = f.read().splitlines()
    except OSError:
        return out
    for line in lines:
        parts = line.split()
        if len(parts) < 2 or parts[0] == "PURGE":
            continue
        if any(parts[1] == p or parts[1].startswith(p + "/") or
               parts[1].startswith(p + "?") for p in exclude):
            continue
        if len(parts) > 3 and parts[3] != "-":
            continue
        out.append((parts[0], parts[1]))
    return out


def _server_path_lookahead(exclude: Sequence[str]) -> str:
    return "".join(f"(?!{p[1:]})" for p in exclude)


def apache_origin(kind: str, origin_host: str, origin_port: int, work_dir: str,
                  exclude: Sequence[str] = SERVER_PATHS,
                  python: str = sys.executable) -> ApacheOrigin:
    """The directives (and files) for one origin kind behind an Apache
    virtual host. `exclude` names the server's own paths, which stay with the
    server. Files are written under `work_dir`."""
    os.makedirs(work_dir, exist_ok=True)
    if kind == "proxy":
        upstream = f"http://{origin_host}:{int(origin_port)}/"
        lines = ["ProxyPreserveHost On"]
        lines += [f'ProxyPass "{p}" "!"' for p in exclude]
        lines += [f'ProxyPass "/" "{upstream}"', f'ProxyPassReverse "/" "{upstream}"']
        return ApacheOrigin(kind, lines, None, ("proxy", "proxy_http"))
    if kind == "cgi":
        root = os.path.join(work_dir, "cgi")
        os.makedirs(root, exist_ok=True)
        shim = write_cgi_shim(os.path.join(root, "origin.cgi"), origin_host, origin_port, python)
        lines = [
            f'ScriptAliasMatch "^(/{_server_path_lookahead(exclude)}.*)$" "{shim}$1"',
            f'<Directory "{root}">',
            "    Options +ExecCGI",
            "    CGIPassAuth On",
            "    Require all granted",
            "</Directory>",
        ]
        return ApacheOrigin(kind, lines, root, ("alias", "cgid"))
    if kind == "static":
        # SSI processing (the INCLUDES filter) is the row's own knob; the
        # kind only allows it.
        root = os.path.join(work_dir, "static")
        shutil.rmtree(root, ignore_errors=True)
        shutil.copytree(STATIC_DIR, root)
        log = os.path.join(work_dir, "static-requests.log")
        open(log, "w").close()
        lines = [
            f'DocumentRoot "{root}"',
            f'<Directory "{root}">',
            "    Options +Includes",
            "    Require all granted",
            "</Directory>",
            # One line per request the virtual host answered, with the
            # handler that produced it: the static origin's request log.
            f'LogFormat "%m %U%q %R %{{{SERVED_FROM_CACHE_NOTE}}}n" {STATIC_LOG_FORMAT}',
            f'CustomLog "{log}" {STATIC_LOG_FORMAT}',
        ]
        return ApacheOrigin(kind, lines, root, ("include",), log)
    raise ValueError(f"origin kind {kind!r} (one of {', '.join(ORIGIN_KINDS)})")
