#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Which responses are compressed next to the operator's own gzip directives.

Without any gzip directive the module sets compression up itself. A bare
``gzip on;`` (what the Debian and Ubuntu nginx.conf has) says where
compression is on, not what it covers: blocks with ``pagespeed on`` then
compress the module's types too, and everything else stays as nginx has it.
An explicit gzip_types, gzip_proxied, gzip_vary or gzip_http_version anywhere
leaves compression to the operator entirely.

Each case starts its own nginx, with the harness's binary and module, in
front of a small origin. In-place optimization is off, so what is seen is
nginx's compression and never a stored compressed copy; the cases of
TestGzipOfOptimizedFiles turn it on.
"""

import gzip
import http.client
import os
import re
import signal
import socket
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import pytest

from nginx.reload import running_workers, wait_until_gone

CSS = b".rule { color: #123456; margin: 0px 0px 0px 0px; }\n" * 200
HTML = b"<html><head></head><body>" + b"<p>some text</p>\n" * 200 + b"</body></html>"
ORIGIN = {
    "/s.css": ("text/css", CSS, {}),
    "/s.js": ("application/javascript", CSS, {}),
    "/old.js": ("application/x-javascript", CSS, {}),
    "/s.svg": ("image/svg+xml", CSS, {}),
    "/s.json": ("application/json", b'{"a": "b"}\n' * 200, {}),
    "/s.xml": ("text/xml", CSS, {}),
    "/s.txt": ("text/plain; charset=utf-8", CSS, {}),
    "/s.csv": ("text/csv", CSS, {}),
    "/s.pdf": ("application/pdf", CSS, {}),
    "/s.png": ("image/png", CSS, {}),
    "/no-transform.css": ("text/css", CSS, {"Cache-Control": "public, No-Transform"}),
    "/vary.css": ("text/css", CSS, {"Vary": "Origin, accept-encoding"}),
    "/vary-other.css": ("text/css", CSS, {"Vary": "Origin"}),
    "/coded.css": ("text/css", gzip.compress(CSS), {"Content-Encoding": "gzip"}),
    # Stored compressed; the site's configuration adds the Content-Encoding.
    "/stored.css": ("text/css", gzip.compress(CSS), {}),
    "/stored.json": ("application/json", gzip.compress(CSS), {}),
    "/p.html": ("text/html; charset=utf-8", HTML, {}),
}
# What the module adds next to `gzip on;`, and what only its own setup covers.
ADDED = ("/s.css", "/s.js", "/old.js", "/s.svg")
AUTOMATIC_ONLY = ("/s.json", "/s.xml", "/s.txt", "/s.csv", "/s.pdf")
PAGE = b"""<html><head><link rel="stylesheet" href="/files/page.css"></head>
<body>text</body></html>
"""


class _Origin(BaseHTTPRequestHandler):
    def do_GET(self):
        content_type, body, headers = ORIGIN[self.path.split("?")[0]]
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for name, value in headers.items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


@pytest.fixture(scope="module")
def origin():
    server = ThreadingHTTPServer(("127.0.0.1", 0), _Origin)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    yield server.server_address[1]
    server.shutdown()
    server.server_close()


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class _Nginx:
    def __init__(self, root, origin_port):
        self.root = root
        self.origin = origin_port
        self.port = _free_port()
        self.process = None
        self.binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
        harness_conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
        if not self.binary or not os.path.exists(harness_conf):
            pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
        with open(harness_conf) as f:
            harness = f.read()
        load = re.search(r"^\s*load_module\s+[^;]+;", harness, re.M)
        if load is None:
            pytest.skip("the module is not loaded")
        self.worker_site = re.search(
            r"pagespeed DaemonSocketPath [^;]+;\s*pagespeed DaemonVolumePath [^;]+;",
            harness)
        self.load_module = load.group(0)

        self.modules = ""

    def write(self, http="", sites="", on="pagespeed on;", location="",
              in_place="off", files="", http_end=""):
        """One site with the module (`on`), one without a pagespeed directive.
        `http` comes above the sites, `http_end` below them.
        /files/ is read from disk, everything else comes from the origin."""
        cache = self.root / "cache"
        cache.mkdir(exist_ok=True)
        www = self.root / "www" / "files"
        www.mkdir(parents=True, exist_ok=True)
        for name, body in (("s.css", CSS), ("page.css", CSS), ("p.html", PAGE),
                           ("stored.css", CSS), ("s.pdf", CSS)):
            if not (www / name).exists():
                (www / name).write_bytes(body)
        (www / "stored.css.gz").write_bytes(gzip.compress(CSS))
        for path in www.iterdir():
            os.utime(path, (1700000000, 1700000000))
        user = "user root;" if os.geteuid() == 0 else ""
        proxy = f"proxy_pass http://127.0.0.1:{self.origin};"
        conf = self.root / "nginx.conf"
        conf.write_text(f"""{self.load_module} {self.modules}
{user}
worker_processes 1;
pid {self.root}/nginx.pid;
error_log {self.root}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {self.root}/t1; proxy_temp_path {self.root}/t2;
  fastcgi_temp_path {self.root}/t3; uwsgi_temp_path {self.root}/t4;
  scgi_temp_path {self.root}/t5;
  types {{ text/css css; text/html html; application/pdf pdf; }}
  pagespeed FileCachePath {cache};
  {http}
  server {{
    listen 127.0.0.1:{self.port};
    server_name with.test;
    {on}
    pagespeed InPlaceResourceOptimization {in_place};
    {sites}
    location / {{ {proxy} }}
    location /files/ {{ root {self.root}/www; expires 1h; {files} }}
    location /inner/ {{ {location} proxy_pass http://127.0.0.1:{self.origin}/; }}
  }}
  server {{
    listen 127.0.0.1:{self.port};
    server_name without.test;
    location / {{ {proxy} }}
  }}
  server {{
    listen 127.0.0.1:{self.port};
    server_name off.test;
    pagespeed off;
    location / {{ {proxy} }}
  }}
  {http_end}
}}
""")
        return conf

    def command(self, *extra):
        return [self.binary, "-p", str(self.root), "-e", "stderr", "-c",
                str(self.root / "nginx.conf"), *extra]

    def start(self, **conf):
        self.write(**conf)
        self.process = subprocess.Popen(
            self.command("-g", "daemon off;"),
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True)
        deadline = time.time() + 30
        while time.time() < deadline:
            if self.process.poll() is not None:
                pytest.fail(f"nginx did not start: {self.process.stderr.read()}")
            try:
                socket.create_connection(("127.0.0.1", self.port), 1).close()
                return self
            except OSError:
                time.sleep(0.1)
        pytest.fail("nginx did not listen in time")

    def stop(self):
        if self.process is not None and self.process.poll() is None:
            self.process.terminate()
            try:
                self.process.wait(20)
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait()

    def fetch(self, path, host="with.test", http10=False, method="GET", **headers):
        """The response with its body as sent."""
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        if http10:
            connection._http_vsn, connection._http_vsn_str = 10, "HTTP/1.0"
        send = {"Host": host, "Accept-Encoding": "gzip"}
        send.update(headers)
        connection.request(method, path, headers=send)
        response = connection.getresponse()
        response.sent = response.read()
        response.vary = [v for k, v in response.getheaders() if k.lower() == "vary"]
        connection.close()
        return response

    def get(self, path, host="with.test", **kwargs):
        """(coding, [Vary lines], decoded body)"""
        response = self.fetch(path, host, **kwargs)
        assert response.status == 200, (path, host, response.status)
        coding = response.getheader("Content-Encoding")
        body = response.sent
        if coding == "gzip":
            body = gzip.decompress(body)
        return coding, response.vary, body

    def coding(self, path, host="with.test", **kwargs):
        return self.get(path, host, **kwargs)[0]


@pytest.fixture
def nginx(tmp_path, origin):
    server = _Nginx(tmp_path, origin)
    yield server
    server.stop()
    log = tmp_path / "error.log"
    if log.exists():
        assert "exited on signal" not in log.read_text(errors="replace")


BARE = "gzip on;"


def _assert_html_as_nginx_has_it(nginx, host):
    """Compressed, and no Accept-Encoding in Vary: gzip_vary is off. (A
    rewritten page has other Vary entries of the module.)"""
    coding, vary, _ = nginx.get("/p.html", host)
    assert coding == "gzip", host
    assert "accept-encoding" not in ", ".join(vary).lower(), (host, vary)


@pytest.mark.nginx_only
class TestGzipTypes:
    def test_bare_gzip_on_covers_the_module_types(self, nginx):
        nginx.start(http=BARE)
        for path in (*ADDED, "/s.css?ver=1"):
            coding, vary, body = nginx.get(path)
            assert (coding, vary) == ("gzip", ["Accept-Encoding"]), path
            assert body == ORIGIN[path.split("?")[0]][1]
        assert nginx.coding("/s.png") is None
        # A client that takes no gzip gets the plain copy, with the same Vary.
        assert nginx.get("/s.css", **{"Accept-Encoding": "identity"}) == (
            None, ["Accept-Encoding"], CSS)

    @pytest.mark.parametrize("order", ["gzip_first", "pagespeed_first"])
    def test_bare_gzip_on_covers_no_other_types(self, nginx, order):
        """JSON and the like are for the operator's own gzip_types."""
        if order == "gzip_first":
            nginx.start(http=BARE)
        else:
            nginx.start(sites=BARE)
        assert nginx.coding("/s.css") == "gzip"
        for path in AUTOMATIC_ONLY:
            assert nginx.get(path) == (None, [], ORIGIN[path][1]), path

    def test_automatic_setup_covers_all_types(self, nginx):
        nginx.start()
        for path in (*ADDED, *AUTOMATIC_ONLY):
            assert nginx.get(path)[:2] == ("gzip", ["Accept-Encoding"]), path

    def test_sites_without_the_module_do_not_change(self, nginx):
        nginx.start(http=BARE)
        for host in ("without.test", "off.test"):
            assert nginx.get("/s.css", host) == (None, [], CSS), host
            _assert_html_as_nginx_has_it(nginx, host)

    def test_off_site_does_not_inherit_the_list(self, nginx):
        """`pagespeed on` for all of http, off in one site."""
        nginx.start(http=f"{BARE} pagespeed on;", on="")
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/s.css", "off.test") == (None, [], CSS)
        _assert_html_as_nginx_has_it(nginx, "off.test")

    def test_off_location_does_not_inherit_the_list(self, nginx):
        nginx.start(http=BARE, location="pagespeed off;")
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/inner/s.css") == (None, [], CSS)
        assert nginx.coding("/inner/p.html") == "gzip"

    def test_gzip_on_in_another_site_only(self, nginx):
        """Any gzip line ends the automatic setup, in every site."""
        nginx.start(http="server { listen 127.0.0.1:%d; server_name third.test;"
                         " gzip on; }" % nginx.port)
        assert nginx.get("/s.css") == (None, [], CSS)
        assert nginx.coding("/p.html") is None

    @pytest.mark.parametrize("state", ["standby", "unplugged"])
    def test_standby_and_unplugged_blocks_get_no_types(self, nginx, state):
        nginx.start(http=BARE, location=f"pagespeed {state};")
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/inner/s.css") == (None, [], CSS)
        assert nginx.coding("/inner/p.html") == "gzip"

    def test_location_nested_in_an_off_location(self, nginx):
        nginx.start(http=BARE, sites="location /outer/ { pagespeed off;"
                    " location /outer/in/ { proxy_pass http://127.0.0.1:%d/; } }"
                    % nginx.origin)
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/outer/in/s.css") == (None, [], CSS)

    @pytest.mark.parametrize("order", ["before", "after"])
    def test_pagespeed_gzip_off_adds_no_types(self, nginx, order):
        off = "pagespeed gzip off;"
        if order == "before":
            nginx.start(http=BARE, on=f"{off} pagespeed on;")
        else:
            nginx.start(http=BARE, sites=off)
        for path in ("/s.css", "/inner/s.css"):
            assert nginx.get(path) == (None, [], CSS)
        _assert_html_as_nginx_has_it(nginx, "with.test")

    def test_pagespeed_gzip_off_and_on_in_locations(self, nginx):
        nginx.start(http=BARE, location="pagespeed gzip off;")
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/inner/s.css") == (None, [], CSS)
        nginx.stop()
        nginx.start(http=f"{BARE} pagespeed gzip off;",
                    location="pagespeed gzip on;")
        assert nginx.get("/s.css") == (None, [], CSS)
        assert nginx.coding("/inner/s.css") == "gzip"

    @pytest.mark.parametrize("order", ["before", "after"])
    def test_directive_order_does_not_matter(self, nginx, order):
        sites = BARE
        if order == "before":
            nginx.start(on=f"{BARE} pagespeed on;")
        else:
            nginx.start(sites=sites)
        assert nginx.coding("/s.css") == "gzip"
        # gzip is on in the one site only.
        assert nginx.coding("/p.html", "without.test") is None
        assert nginx.coding("/p.html", "off.test") is None

    def test_gzip_off_in_a_location_stays_off(self, nginx):
        nginx.start(http=BARE, location="gzip off;")
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.get("/inner/s.css") == (None, [], CSS)
        assert nginx.coding("/inner/p.html") is None

    def test_gzip_off_in_the_site_stays_off(self, nginx):
        nginx.start(http=BARE, sites="gzip off;")
        assert nginx.get("/s.css") == (None, [], CSS)
        assert nginx.coding("/p.html") is None
        assert nginx.coding("/p.html", "without.test") == "gzip"

    def test_gzip_off_above_and_on_in_a_location(self, nginx):
        nginx.start(http="gzip off;", location="gzip on;")
        assert nginx.coding("/s.css") is None
        assert nginx.coding("/p.html") is None
        assert nginx.coding("/inner/s.css") == "gzip"

    def test_gzip_off_alone_turns_nothing_on(self, nginx):
        nginx.start(location="gzip off;")
        for path in ("/s.css", "/p.html", "/inner/s.css", "/inner/p.html"):
            assert nginx.coding(path) is None, path

    @pytest.mark.parametrize("directive", [
        "gzip_types application/json;", "gzip_types text/html;",
        "gzip_proxied off;", "gzip_vary off;",
        "gzip_http_version 1.1;"])
    @pytest.mark.parametrize("where", ["http", "location"])
    def test_other_directives_leave_it_to_the_operator(
            self, nginx, directive, where):
        if where == "http":
            nginx.start(http=f"{BARE} {directive}")
        else:
            nginx.start(http=BARE, location=directive)
        assert nginx.get("/s.css") == (None, [], CSS)
        assert nginx.coding("/inner/s.css") is None
        assert nginx.coding("/p.html") == "gzip"

    def test_html_is_compressed_as_before(self, nginx):
        """No new HTML: proxied and HTTP/1.0 requests stay uncompressed."""
        nginx.start(http=BARE)
        for host in ("with.test", "without.test"):
            _assert_html_as_nginx_has_it(nginx, host)
            assert nginx.coding("/p.html", host, Via="1.1 proxy") is None
            assert nginx.coding("/p.html", host, http10=True) is None

    def test_module_types_through_a_proxy(self, nginx):
        nginx.start(http=BARE)
        assert nginx.coding("/s.css", Via="1.1 proxy") == "gzip"
        assert nginx.coding("/s.css", http10=True) == "gzip"
        assert nginx.coding("/s.css", "without.test", Via="1.1 proxy") is None

    @pytest.mark.parametrize("own, html, css", [
        ("gzip on;", None, "gzip"),
        ("gzip on; gzip_types text/css;", None, None),
        ("gzip on; gzip_types text/css; gzip_proxied any;", "gzip", "gzip"),
        ("gzip_proxied any; gzip on; gzip_types text/css;", "gzip", "gzip"),
        ("gzip on; gzip_proxied any;", "gzip", None),
        # The rewritten page has a Cache-Control, the stylesheet has not.
        ("gzip on; gzip_types text/css; gzip_proxied no_etag;", None, "gzip"),
        ("gzip on; gzip_types text/css; gzip_proxied off;", None, None),
        ("gzip off;", None, None),
    ])
    @pytest.mark.parametrize("where", [
        "above", "below", "http_below", "location_below", "http_end"])
    def test_requests_through_a_proxy_follow_the_own_directives(
            self, nginx, where, own, html, css):
        """The same answers wherever the lines are, seen from `pagespeed on`."""
        path = ""
        if where == "above":
            nginx.start(on=f"{own} pagespeed on;")
        elif where == "below":
            nginx.start(sites=own)
        elif where == "http_below":
            nginx.start(http=f"pagespeed on; {own}", on="")
        elif where == "location_below":
            nginx.start(location=f"pagespeed on; {own}")
            path = "/inner"
        else:
            # Set in http only: the site and its location inherit it.
            nginx.start(location="pagespeed on;", http_end=own)
            path = "/inner"
        via = {"Via": "1.1 proxy"}
        assert (nginx.coding(f"{path}/p.html", **via),
                nginx.coding(f"{path}/s.css", **via)) == (html, css)
        direct = None if "gzip off" in own else "gzip"
        assert nginx.coding(f"{path}/p.html") == direct

    @pytest.mark.parametrize("order", ["above", "below"])
    def test_documented_own_list(self, nginx, order):
        """The example of the install guide, on either side of `pagespeed on`."""
        own = ("gzip on; gzip_types text/css application/javascript"
               " text/javascript image/svg+xml; gzip_proxied any; gzip_vary on;")
        if order == "above":
            nginx.start(on=f"{own} pagespeed on;")
        else:
            nginx.start(sites=own)
        for headers in ({}, {"Via": "1.1 proxy"}):
            for path in ("/s.css", "/s.js", "/s.svg"):
                assert nginx.get(path, **headers)[:2] == (
                    "gzip", ["Accept-Encoding"]), (path, headers)
            assert nginx.coding("/p.html", **headers) == "gzip"
            assert nginx.coding("/s.json", **headers) is None

    def test_no_transform_is_left_alone(self, nginx):
        nginx.start(http=BARE, location="add_header Cache-Control no-transform;")
        for path in ("/no-transform.css", "/inner/s.css"):
            assert nginx.get(path) == (None, [], CSS), path

    def test_no_transform_does_not_stop_the_automatic_setup(self, nginx):
        """As documented for a configuration without a gzip directive."""
        nginx.start()
        assert nginx.coding("/no-transform.css") == "gzip"

    @pytest.mark.parametrize("http", [BARE, ""], ids=["bare", "automatic"])
    def test_static_file_revalidates(self, nginx, http):
        nginx.start(http=http)
        plain = nginx.fetch("/files/s.css", **{"Accept-Encoding": "identity"})
        coded = nginx.fetch("/files/s.css")
        assert coded.getheader("Content-Encoding") == "gzip"
        assert coded.getheader("ETag") == "W/" + plain.getheader("ETag")
        for etag in (plain.getheader("ETag"), coded.getheader("ETag")):
            again = nginx.fetch("/files/s.css", **{"If-None-Match": etag})
            assert (again.status, again.sent) == (304, b""), etag
            assert again.getheader("Content-Encoding") is None

    def test_range_request(self, nginx):
        """A compressed answer has no ranges; a plain one keeps them."""
        nginx.start(http=BARE)
        coded = nginx.fetch("/files/s.css", Range="bytes=0-9")
        assert (coded.status, coded.getheader("Accept-Ranges")) == (200, None)
        assert gzip.decompress(coded.sent) == CSS
        plain = nginx.fetch("/files/s.css", Range="bytes=0-9",
                            **{"Accept-Encoding": "identity"})
        assert (plain.status, plain.sent) == (206, CSS[:10])
        document = nginx.fetch("/files/s.pdf", Range="bytes=0-9")
        assert (document.status, document.sent) == (206, CSS[:10])

    def test_head_request(self, nginx):
        """The headers of the GET answer, without the body."""
        nginx.start(http=BARE)
        head = nginx.fetch("/files/s.css", method="HEAD")
        got = nginx.fetch("/files/s.css")
        assert (head.status, head.sent) == (200, b"")
        for name in ("Content-Encoding", "Vary", "ETag"):
            assert head.getheader(name) == got.getheader(name), name

    def test_stored_gzip_copy_has_the_same_vary(self, nginx):
        """gzip_static: every copy of the file names Accept-Encoding."""
        built = subprocess.run([nginx.binary, "-V"], capture_output=True,
                               text=True, timeout=60).stderr
        if "http_gzip_static_module" not in built:
            pytest.skip("nginx has no gzip_static")
        nginx.start(http=BARE, files="gzip_static on;")
        # The stored copy itself, which has a length; a compressed one has not.
        assert nginx.fetch("/files/stored.css").getheader("Content-Length")
        for headers in ({}, {"Accept-Encoding": "identity"}, {"Via": "1.1 proxy"}):
            _, vary, body = nginx.get("/files/stored.css", **headers)
            assert (vary, body) == (["Accept-Encoding"], CSS), headers

    def test_brotli_copy_has_the_same_vary(self, nginx):
        """Every copy of a file names Accept-Encoding, whoever compressed it."""
        # Debian and Ubuntu: the libnginx-mod-http-brotli-filter package.
        nginx.modules = ("load_module"
                         " /usr/lib/nginx/modules/ngx_http_brotli_filter_module.so;")
        brotli = "brotli on; brotli_types text/css application/json;"
        nginx.write(http=f"{BARE} {brotli}")
        if subprocess.run(nginx.command("-t"), capture_output=True, timeout=60).returncode:
            pytest.skip("this nginx has no brotli module")
        nginx.start(http=f"{BARE} {brotli}")
        for accept, coding in (("br", "br"), ("gzip, br", "br"),
                               ("gzip", "gzip"), ("identity", None)):
            response = nginx.fetch("/s.css", **{"Accept-Encoding": accept})
            assert response.getheader("Content-Encoding") == coding, accept
            assert response.vary == ["Accept-Encoding"], accept
        # Not a type the module adds: brotli alone decides, as without it.
        response = nginx.fetch("/s.json", **{"Accept-Encoding": "br"})
        assert (response.getheader("Content-Encoding"), response.vary) == ("br", [])

    def test_vary_added_by_the_configuration_stays(self, nginx):
        nginx.start(http=BARE, location="add_header Vary Origin;")
        coding, vary, _ = nginx.get("/inner/s.css")
        assert (coding, sorted(vary)) == ("gzip", ["Accept-Encoding", "Origin"])

    @pytest.mark.parametrize("http", [BARE, ""], ids=["bare", "automatic"])
    def test_vary_names_accept_encoding_once(self, nginx, http):
        nginx.start(http=http)
        assert nginx.get("/vary.css")[:2] == ("gzip", ["Origin, accept-encoding"])
        coding, vary, _ = nginx.get("/vary-other.css")
        assert coding == "gzip"
        assert sorted(vary) == ["Accept-Encoding", "Origin"]

    @pytest.mark.parametrize("http", [BARE, ""], ids=["bare", "automatic"])
    def test_coded_origin_response_passes(self, nginx, http):
        nginx.start(http=http)
        assert nginx.get("/coded.css") == ("gzip", [], CSS)

    @pytest.mark.parametrize("http", [BARE, ""], ids=["bare", "automatic"])
    def test_compressed_file_labelled_by_add_header(self, nginx, http):
        """nginx does not see the coding add_header states; the body must not
        be compressed a second time."""
        nginx.start(http=http, location="add_header Content-Encoding gzip;")
        for path in ("/inner/stored.css", "/inner/stored.json"):
            response = nginx.fetch(path)
            assert response.headers.get_all("Content-Encoding") == ["gzip"], path
            assert gzip.decompress(response.sent) == CSS, path

    def test_reload_starts_afresh(self, nginx):
        """A bare gzip on, then the operator's own list, then no directive."""
        nginx.start(http=BARE)
        assert nginx.coding("/s.css") == "gzip"

        def reload_until(expected, before, **conf):
            """Until then every answer is right for the one or the other."""
            workers = running_workers(nginx.root / "error.log")
            nginx.write(**conf)
            subprocess.run(nginx.command("-s", "reload"), check=True, timeout=60)
            deadline = time.time() + 30
            while time.time() < deadline:
                seen = (nginx.coding("/s.css"),
                        nginx.coding("/p.html", Via="1.1 proxy"))
                assert all(coding in (old, new) for coding, old, new
                           in zip(seen, before, expected)), (seen, before, expected)
                if seen == expected:
                    wait_until_gone(nginx.root / "error.log", workers)
                    return
                time.sleep(0.2)
            pytest.fail(f"no answer of the new configuration: {expected}")

        reload_until((None, None), ("gzip", None), http=f"{BARE} gzip_types text/xml;")
        # The full automatic setup compresses HTML for proxies too.
        reload_until(("gzip", "gzip"), (None, None))
        reload_until(("gzip", None), ("gzip", "gzip"), http=BARE)
        # A refused configuration changes nothing.
        nginx.write(http="gzip_types text/xml; no_such_directive;")
        assert subprocess.run(nginx.command("-t"), timeout=60,
                              capture_output=True).returncode != 0
        nginx.process.send_signal(signal.SIGHUP)
        time.sleep(2)
        assert nginx.coding("/s.css") == "gzip"
        assert nginx.coding("/p.html", Via="1.1 proxy") is None


@pytest.mark.nginx_only
class TestGzipOfOptimizedFiles:
    """The files the module serves itself, with in-place optimization on."""

    def _until(self, nginx, path, ready):
        deadline = time.time() + 60
        while time.time() < deadline:
            seen = nginx.get(path)
            if ready(seen):
                return seen
            time.sleep(0.5)
        pytest.fail(f"{path}: {seen[0]}, {seen[1]}, {len(seen[2])} bytes")

    def _assert_optimized_css_is_compressed(self, nginx, path):
        coding, vary, body = self._until(
            nginx, path, lambda seen: len(seen[2]) < len(CSS))
        assert (coding, vary) == ("gzip", ["Accept-Encoding"])
        assert body.startswith(b".rule{")

    def test_in_place(self, nginx):
        nginx.start(http=BARE, in_place="on")
        self._assert_optimized_css_is_compressed(nginx, "/files/s.css")

    def test_pagespeed_url(self, nginx):
        nginx.start(http=BARE, in_place="on",
                    sites="pagespeed RewriteLevel PassThrough;"
                          " pagespeed EnableFilters extend_cache;")
        _, _, page = self._until(nginx, "/files/p.html",
                                 lambda seen: b".pagespeed.ce." in seen[2])
        url = re.search(rb'href="([^"]+\.pagespeed\.ce\.[^"]+)"', page).group(1).decode()
        path = "/" + url.split("/", 3)[3] if "://" in url else url
        if not path.startswith("/"):
            path = "/files/" + path
        assert nginx.get(path) == ("gzip", ["Accept-Encoding"], CSS)

    @pytest.mark.requires_fixture("daemon_arm")
    def test_file_of_the_optimizer_worker(self, nginx):
        assert nginx.worker_site is not None
        nginx.start(http=BARE, in_place="on", sites=nginx.worker_site.group(0))
        self._assert_optimized_css_is_compressed(nginx, "/files/s.css")
        # With a query the original is served; it is compressed all the same.
        assert nginx.get("/files/s.css?ver=1") == ("gzip", ["Accept-Encoding"], CSS)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
