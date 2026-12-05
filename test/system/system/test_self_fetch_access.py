#!/usr/bin/env python3
# Copyright (c) 2026 We-Amp B.V.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

"""The module's own fetches do not pass access rules that admit by address.

The module fetches the inputs of an optimized resource from the same server,
from the address the request arrived on (or over loopback). An access rule
that admits local clients would admit that fetch, so a non-local client
could read a location restricted to local clients by asking for an
optimized URL whose input lies in it. The optimized URL below is named from
an open directory, so the request itself is outside the restricted location
and only its input is inside.

TestSelfFetchAccessPrimed has a local client read a restricted stylesheet
first, so the server has served it (and the module may have stored that
response) before a non-local client asks for optimized URLs and a page that
name it.

The non-local client, on one host:
- nginx: connects to loopback from this host's non-loopback address, so its
  peer is not local while the request arrives on loopback, and the module's
  fetch therefore comes from loopback ("allow 127.0.0.1").
- Apache: "Require local" admits a client on the server's own address too,
  so the vhost trusts loopback as a forwarding proxy and the client connects
  from loopback to this host's non-loopback address naming a remote address
  in X-Forwarded-For; the module's fetch goes to that non-loopback address,
  from that address.

A forwarded client keeps its own address whatever its request headers:
TestSelfFetchMarkerFromForwardedClient (Apache, through mod_remoteip) and
TestSelfFetchMarkerBehindRealip (nginx, through realip, on a throwaway
server) keep a deny rule on the client's address in force.
"""

import http.client
import os
import pathlib
import re
import shutil
import signal
import socket
import subprocess
import tempfile
import time
import urllib.parse
from typing import Dict, List, Tuple

import pytest

HOST = "self-fetch-access.example.com"
BASE = "/mod_pagespeed_test/self_fetch_access"
OPEN_CSS = f"{BASE}/open/plain.css"
HELD_CSS = f"{BASE}/local_only/held.css"
OPEN_MARKER = "sfa-open-marker"
HELD_MARKER = "sfa-held-marker"
# Optimized-resource URLs. ",_" is an escaped "/": the held one's input is
# ../local_only/held.css relative to the open directory. "A." is the
# stylesheet filter's own name prefix.
OPEN_OPTIMIZED = f"{BASE}/open/A.plain.css.pagespeed.cf.0.css"
HELD_OPTIMIZED = f"{BASE}/open/A...,_local_only,_held.css.pagespeed.cf.0.css"
# The packaged admin location's configuration page, named the same way (three
# levels up from the open directory).
ADMIN_OPTIMIZED = f"{BASE}/open/..,_..,_..,_pagespeed_admin,_config.pagespeed.ce.0.css"
# A documentation address (RFC 5737) standing for the remote client.
REMOTE_CLIENT = "192.0.2.77"
# Read by a local client before the non-local client asks for it.
PRIMED_CSS = f"{BASE}/local_only/primed.css"
PRIMED_MARKER = "sfa-primed-marker"
# Held for local clients in a location that waits for optimized responses.
WAIT_CSS = f"{BASE}/local_only_wait/wait.css"
WAIT_MARKER = "sfa-wait-marker"
# An open page linking plain.css and ../local_only/primed.css; the query
# turns on the filters that combine and inline stylesheets into the page.
PRIMED_PAGE = (f"{BASE}/open/primed.html"
               "?PageSpeedFilters=combine_css,inline_css,rewrite_css")
# Refused to REMOTE_CLIENT by a deny rule and open to every other client.
DENIED_CSS = f"{BASE}/remote_denied/denied.css"
DENIED_MARKER = "sfa-denied-marker"
# In a location that admits only this host's address.
SHELF_MARKER = "sfa-shelf-marker"
# The User-Agent of the forwarded test client.
MARKED_USER_AGENT = "sfa-forwarded-client mod_pagespeed-test"


def _non_loopback_address() -> str:
    """This host's first non-127 IPv4 address."""
    probe = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        probe.connect(("10.255.255.255", 1))  # no packet is sent
        address = probe.getsockname()[0]
    except OSError:
        address = ""
    finally:
        probe.close()
    if address and not address.startswith("127."):
        return address
    out = subprocess.run(["hostname", "-I"], capture_output=True, text=True)
    for candidate in out.stdout.split():
        if "." in candidate and not candidate.startswith("127."):
            return candidate
    pytest.fail("this host has no non-loopback IPv4 address to make a non-local request from")


def _port() -> int:
    port = os.environ.get("PAGESPEED_SELF_FETCH_ACCESS_PORT")
    if not port:
        pytest.fail("PAGESPEED_SELF_FETCH_ACCESS_PORT is not set by the lane")
    return int(port)


def _remote_get(server_config, path: str,
                user_agent: str = "") -> Tuple[int, str]:
    """GET path on the self-fetch-access vhost as a non-local client."""
    own = _non_loopback_address()
    headers: Dict[str, str] = {"Host": HOST}
    if user_agent:
        headers["User-Agent"] = user_agent
    if server_config.is_nginx:
        connect_to, source = "127.0.0.1", own
    else:
        connect_to, source = own, "127.0.0.1"
        headers["X-Forwarded-For"] = REMOTE_CLIENT
    conn = http.client.HTTPConnection(connect_to, _port(), timeout=30,
                                      source_address=(source, 0))
    try:
        conn.request("GET", path, headers=headers)
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


def _local_get(path: str) -> Tuple[int, str]:
    """GET path on the self-fetch-access vhost as a local client."""
    conn = http.client.HTTPConnection("127.0.0.1", _port(), timeout=30,
                                      source_address=("127.0.0.1", 0))
    try:
        conn.request("GET", path, headers={"Host": HOST})
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


def _url_segment(url: str) -> str:
    """The module's encoding of one input URL into an optimized-URL name."""
    out = []
    i = 0
    while i < len(url):
        if url.startswith("http://", i):
            out.append(",h")
            i += len("http://")
            continue
        c = url[i]
        i += 1
        if c == "/":
            out.append(",_")
        elif c == ",":
            out.append(",,")
        elif c.isalnum() or c in "._=-":
            out.append(c)
        else:
            out.append(f",{ord(c):02X}")
    return "".join(out)


def _primed_optimized_urls() -> List[str]:
    """Optimized URLs, named from the open directory, whose input is
    primed.css: relative, absolute on the site's own origin (with and
    without the port), and combined with an open stylesheet."""
    absolute = [f"http://{HOST}{PRIMED_CSS}",
                f"http://{HOST}:{_port()}{PRIMED_CSS}"]
    names = ["..,_local_only,_primed.css"] + [_url_segment(a) for a in absolute]
    urls = [f"{BASE}/open/A.{name}.pagespeed.cf.0.css" for name in names]
    urls.append(f"{BASE}/open/plain.css+..,_local_only,_primed.css"
                ".pagespeed.cc.0.css")
    return urls


def _describe(status: int, body: str) -> str:
    return f"HTTP {status}: {body[:300]!r}"


@pytest.mark.requires_fixture("self_fetch_access")
class TestSelfFetchAccess:
    """A non-local client cannot read a local-only location through the module."""

    def test_non_local_client_is_refused_directly(self, server_config):
        # The premise: this client is not local to the location's rule.
        status, body = _remote_get(server_config, HELD_CSS)
        assert status == 403, _describe(status, body)
        assert HELD_MARKER not in body

    def test_unrestricted_stylesheet_is_still_optimized(self, server_config):
        status, body = _remote_get(server_config, OPEN_OPTIMIZED)
        assert status == 200, _describe(status, body)
        assert OPEN_MARKER in body, _describe(status, body)
        # Optimized: the source's comment and spacing are gone.
        assert "/*" not in body, _describe(status, body)

    def test_restricted_stylesheet_is_not_served_through_optimized_url(self, server_config):
        status, body = _remote_get(server_config, HELD_OPTIMIZED)
        assert HELD_MARKER not in body, (
            "a location restricted to local clients was read by a non-local "
            f"client through an optimized URL: {_describe(status, body)}")
        assert status != 200, _describe(status, body)

    @pytest.mark.apache_only  # the packaged Apache configuration's admin blocks
    def test_packaged_admin_location_is_not_served_through_optimized_url(self, server_config):
        status, body = _remote_get(server_config, "/pagespeed_admin/config")
        assert status == 403, _describe(status, body)
        status, body = _remote_get(server_config, ADMIN_OPTIMIZED)
        assert "pagespeed_admin" not in body and "FileCachePath" not in body, (
            "the packaged admin location was read by a non-local client "
            f"through an optimized URL: {_describe(status, body)}")
        assert status != 200, _describe(status, body)



@pytest.mark.requires_fixture("self_fetch_access")
class TestSelfFetchAccessPrimed:
    """After a local client read a restricted stylesheet, a non-local client
    still gets none of it through the module."""

    def test_local_client_reads_restricted_stylesheet(self, server_config):
        # Several reads, so the in-place path has seen and stored it.
        for _ in range(3):
            status, body = _local_get(PRIMED_CSS)
            assert status == 200, _describe(status, body)
            assert PRIMED_MARKER in body, _describe(status, body)
            time.sleep(0.5)

    def test_non_local_client_is_refused_directly(self, server_config):
        status, body = _remote_get(server_config, PRIMED_CSS)
        assert status == 403, _describe(status, body)
        assert PRIMED_MARKER not in body

    def test_restricted_stylesheet_is_not_served_through_optimized_urls(
            self, server_config):
        for attempt in range(3):
            for url in _primed_optimized_urls():
                status, body = _remote_get(server_config, url)
                assert PRIMED_MARKER not in body, (
                    "a stylesheet restricted to local clients was read by a "
                    f"non-local client through {url} (attempt {attempt}): "
                    f"{_describe(status, body)}")
            time.sleep(0.5)

    def test_restricted_stylesheet_is_not_in_an_open_page(self, server_config):
        seen_optimized = set()
        for attempt in range(8):
            status, body = _remote_get(server_config, PRIMED_PAGE)
            assert status == 200, _describe(status, body)
            assert PRIMED_MARKER not in body, (
                "a stylesheet restricted to local clients was inlined into a "
                f"page served to a non-local client (attempt {attempt}): "
                f"{_describe(status, body)}")
            seen_optimized.update(
                re.findall(r'href="([^"]*\.pagespeed\.[^"]*)"', body))
            time.sleep(0.5)
        for href in sorted(seen_optimized):
            parts = urllib.parse.urlsplit(
                urllib.parse.urljoin(f"http://{HOST}{BASE}/open/", href))
            path = parts.path + (f"?{parts.query}" if parts.query else "")
            status, body = _remote_get(server_config, path)
            assert PRIMED_MARKER not in body, (
                "a stylesheet restricted to local clients was read by a "
                f"non-local client through {href} named by an open page: "
                f"{_describe(status, body)}")

    def test_unrestricted_stylesheet_is_still_optimized(self, server_config):
        status, body = _remote_get(server_config, OPEN_OPTIMIZED)
        assert status == 200, _describe(status, body)
        assert OPEN_MARKER in body and "/*" not in body, _describe(status, body)

    def test_local_client_still_reads_restricted_stylesheet(self, server_config):
        status, body = _local_get(PRIMED_CSS)
        assert status == 200, _describe(status, body)
        assert PRIMED_MARKER in body, _describe(status, body)


@pytest.mark.requires_fixture("self_fetch_access")
@pytest.mark.apache_only  # the vhost's local_only_wait location
class TestSelfFetchAccessWaitForOptimized:
    """A location that holds responses back for the optimized version and
    refuses the module's own fetch keeps serving its local clients."""

    def test_local_client_reads_restricted_stylesheet(self, server_config):
        for attempt in range(6):
            status, body = _local_get(WAIT_CSS)
            assert status == 200, f"attempt {attempt}: {_describe(status, body)}"
            assert WAIT_MARKER in body, f"attempt {attempt}: {_describe(status, body)}"
            time.sleep(0.5)


@pytest.mark.apache_only  # the forwarded client of the Apache fixture
@pytest.mark.requires_fixture("self_fetch_access")
class TestSelfFetchMarkerFromForwardedClient:
    """A forwarded client keeps its address whatever its request headers."""

    def test_deny_rule_refuses_the_client(self, server_config):
        status, body = _remote_get(server_config, DENIED_CSS)
        assert status == 403, _describe(status, body)

    def test_fetch_marker_does_not_lift_the_deny_rule(self, server_config):
        status, body = _remote_get(server_config, DENIED_CSS,
                                   user_agent=MARKED_USER_AGENT)
        assert DENIED_MARKER not in body, (
            "the deny rule did not refuse the forwarded client: "
            f"{_describe(status, body)}")
        assert status == 403, _describe(status, body)

    def test_other_clients_read_the_location(self, server_config):
        status, body = _local_get(DENIED_CSS)
        assert status == 200, _describe(status, body)
        assert DENIED_MARKER in body, _describe(status, body)


def _free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def _stop_nginx(binary: str, args: List[str], pid_file: pathlib.Path) -> None:
    """Stops the throwaway nginx; signals only a verified master process."""
    subprocess.run([binary, "-s", "stop"] + args, capture_output=True,
                   timeout=30)
    deadline = time.time() + 10
    while pid_file.exists() and time.time() < deadline:
        time.sleep(0.1)
    try:
        pid = int(pid_file.read_text().strip())
    except (OSError, ValueError):
        return
    try:
        exe = os.path.realpath(f"/proc/{pid}/exe")
    except OSError:
        return
    if pid > 1 and exe == os.path.realpath(binary):
        try:
            os.kill(pid, signal.SIGTERM)
        except OSError:
            pass


@pytest.fixture
def realip_servers():
    """A throwaway nginx: a proxy on this host in front of a site with realip.

    The site refuses REMOTE_CLIENT by address everywhere, and in local/ admits
    loopback only.
    """
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    version = subprocess.run([binary, "-V"], capture_output=True, text=True)
    if "--with-http_realip_module" not in version.stderr + version.stdout:
        pytest.skip("this nginx is built without the realip module")
    m = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    module_line = m.group(0) if m else ""
    # World-readable, for a worker that runs as another user.
    base = pathlib.Path(tempfile.mkdtemp(prefix="nginx-self-fetch-realip-"))
    base.chmod(0o755)
    for d, mode in (("cache", 0o777), ("www", 0o755), ("www/local", 0o755)):
        (base / d).mkdir()
        (base / d).chmod(mode)
    for name, text in (("www/open.css", f".{OPEN_MARKER} {{ color: red; }}\n"),
                       ("www/local/held.css",
                        f".{HELD_MARKER} {{ color: red; }}\n")):
        (base / name).write_text(text)
        (base / name).chmod(0o644)
    front, site = _free_port(), _free_port()
    log = base / "error.log"
    (base / "nginx.conf").write_text(f"""{module_line}
worker_processes 1;
pid {base}/nginx.pid;
error_log {log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  types {{ text/css css; text/html html; }}
  pagespeed FileCachePath {base}/cache;
  server {{
    listen 127.0.0.1:{front};
    pagespeed off;
    location / {{
      proxy_pass http://127.0.0.1:{site};
      proxy_set_header X-Forwarded-For {REMOTE_CLIENT};
    }}
  }}
  server {{
    listen 127.0.0.1:{site};
    root {base}/www;
    pagespeed on;
    pagespeed RewriteLevel PassThrough;
    set_real_ip_from 127.0.0.1;
    real_ip_header X-Forwarded-For;
    deny {REMOTE_CLIENT};
    location ^~ /local/ {{ allow 127.0.0.1; deny all; }}
  }}
}}
""")
    args = ["-p", str(base), "-e", str(log), "-c", str(base / "nginx.conf")]
    run = subprocess.run([binary] + args, capture_output=True, text=True,
                         timeout=60)
    assert run.returncode == 0, run.stderr
    try:
        deadline = time.time() + 30
        while True:
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", site)) == 0:
                    break
            assert time.time() < deadline, "nginx did not start"
            time.sleep(0.1)
        yield front, site, log
    finally:
        _stop_nginx(binary, args, base / "nginx.pid")
        shutil.rmtree(base, ignore_errors=True)


def _get(port: int, path: str, user_agent: str = "") -> Tuple[int, str]:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=30)
    try:
        headers = {"User-Agent": user_agent} if user_agent else {}
        conn.request("GET", path, headers=headers)
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


@pytest.mark.nginx_only
@pytest.mark.requires_module
class TestSelfFetchMarkerBehindRealip:
    """realip's client keeps its address, the module's fetch still does not."""

    def test_fetch_marker_does_not_lift_a_deny_rule(self, realip_servers):
        front, _, log = realip_servers
        status, body = _get(front, "/open.css")
        assert status == 403, _describe(status, body)
        status, body = _get(front, "/open.css", user_agent=MARKED_USER_AGENT)
        assert OPEN_MARKER not in body, (
            "the deny rule did not refuse the forwarded client: "
            f"{_describe(status, body)} {log.read_text()[-2000:]}")
        assert status == 403, _describe(status, body)

    def test_module_fetch_is_still_refused_by_a_local_rule(self, realip_servers):
        _, site, _ = realip_servers
        status, body = _get(site, "/local/held.css")
        assert status == 200 and HELD_MARKER in body, _describe(status, body)
        status, body = _get(site, "/local,_held.css.pagespeed.ce.0.css")
        assert HELD_MARKER not in body, (
            "the module's own fetch passed a rule that admits local clients: "
            f"{_describe(status, body)}")


@pytest.fixture
def same_host_front():
    """A throwaway front nginx on this host in front of a site with the module.

    /shelf/ admits only this host's address.
    """
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    version = subprocess.run([binary, "-V"], capture_output=True, text=True)
    if "--with-http_realip_module" not in version.stderr + version.stdout:
        pytest.skip("this nginx is built without the realip module")
    m = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    if not m:
        pytest.skip("needs the module loaded with load_module")
    own = _non_loopback_address()
    base = pathlib.Path(tempfile.mkdtemp(prefix="nginx-same-host-front-"))
    base.chmod(0o755)
    for d, mode in (("cache", 0o777), ("www", 0o755), ("www/shelf", 0o755),
                    ("front", 0o755)):
        (base / d).mkdir()
        (base / d).chmod(mode)
    (base / "www/shelf/item.css").write_text(f".{SHELF_MARKER} {{ color: red; }}\n")
    (base / "www/shelf/item.css").chmod(0o644)
    front, site = _free_port(), _free_port()
    (base / "site.conf").write_text(f"""{m.group(0)}
worker_processes 1;
pid {base}/nginx.pid;
error_log {base}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  types {{ text/css css; }}
  pagespeed FileCachePath {base}/cache;
  server {{
    listen 127.0.0.1:{site};
    root {base}/www;
    pagespeed on;
    pagespeed RewriteLevel PassThrough;
    pagespeed Domain http://{own}:{front};
    set_real_ip_from 127.0.0.1;
    real_ip_header X-Forwarded-For;
    location ^~ /shelf/ {{ allow {own}; deny all; }}
  }}
}}
""")
    (base / "front.conf").write_text(f"""worker_processes 1;
pid {base}/front/nginx.pid;
error_log {base}/front/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {base}/front/body;
  proxy_temp_path {base}/front/proxy;
  server {{
    listen {own}:{front};
    location / {{
      proxy_pass http://127.0.0.1:{site};
      proxy_set_header Host $http_host;
      proxy_set_header X-Forwarded-For $remote_addr;
    }}
  }}
}}
""")
    servers = [
        (["-p", str(base), "-e", str(base / "error.log"),
          "-c", str(base / "site.conf")], base / "nginx.pid"),
        (["-p", str(base / "front"), "-e", str(base / "front/error.log"),
          "-c", str(base / "front.conf")], base / "front/nginx.pid"),
    ]
    try:
        for args, _ in servers:
            run = subprocess.run([binary] + args, capture_output=True,
                                 text=True, timeout=60)
            assert run.returncode == 0, run.stderr
        deadline = time.time() + 30
        for address, port in ((own, front), ("127.0.0.1", site)):
            while True:
                with socket.socket() as s:
                    if s.connect_ex((address, port)) == 0:
                        break
                assert time.time() < deadline, "nginx did not start"
                time.sleep(0.1)
        yield own, front, base / "error.log"
    finally:
        for args, pid_file in servers:
            _stop_nginx(binary, args, pid_file)
        shutil.rmtree(base, ignore_errors=True)


def _get_from(source: str, address: str, port: int,
              path: str) -> Tuple[int, str]:
    conn = http.client.HTTPConnection(address, port, timeout=30,
                                      source_address=(source, 0))
    try:
        conn.request("GET", path)
        response = conn.getresponse()
        return response.status, response.read().decode("utf-8", "replace")
    finally:
        conn.close()


@pytest.mark.nginx_only
@pytest.mark.requires_module
class TestSelfFetchThroughASameHostFront:
    """The module's fetch through a front on this host is still refused."""

    def test_location_admits_only_this_hosts_address(self, same_host_front):
        own, front, _ = same_host_front
        status, body = _get_from("127.0.0.1", own, front, "/shelf/item.css")
        assert status == 403, _describe(status, body)
        status, body = _get_from(own, own, front, "/shelf/item.css")
        assert status == 200 and SHELF_MARKER in body, _describe(status, body)

    def test_module_fetch_is_refused_by_a_host_address_rule(
            self, same_host_front):
        own, front, log = same_host_front
        for _ in range(3):
            status, body = _get_from("127.0.0.1", own, front,
                                     "/shelf,_item.css.pagespeed.ce.0.css")
            assert SHELF_MARKER not in body, (
                "the location's content was served to a client it refuses: "
                f"{_describe(status, body)} {log.read_text()[-2000:]}")
            time.sleep(0.5)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
