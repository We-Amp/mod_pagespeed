#!/usr/bin/env python3
# Copyright 2024 Google LLC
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

"""nginx internally-redirected-request tests.

In-place optimization leaves internally redirected requests to the server:
it does not look them up and does not record them. Response headers already
set on a request (kept by nginx across an internal redirect) survive.

The module answers the URL of the request line itself (a .pagespeed.
resource, a MapProxyDomain path, a cache purge) only on the pass that request
line started. A pass after an internal redirect (error_page in every form,
try_files, index, a named location) is left to the server; a rewrite in the
rewrite phases is not such a redirect.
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
from typing import Callable, Dict, Optional

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_contains,
    assert_http_status,
)
from pagespeed_test_framework.stats import settled_stats

# The statistics assertions below read server-wide counters and one origin
# access log: this file cannot share the server with parallel workers.
if os.environ.get("PYTEST_XDIST_WORKER"):
    pytest.skip(
        "reads server-wide counters; run without parallel workers",
        allow_module_level=True,
    )

UNOPTIMIZED = "margin : 0px"
INSERTED = "ipro_recorder_inserted_into_cache"
NOT_IN_CACHE = "ipro_not_in_cache"


def _origin_log_count() -> int:
    with open(os.environ["PAGESPEED_REDIRECT_ORIGIN_LOG"]) as f:
        return sum(1 for _ in f)


def _wait_for_origin_log_count(expected: int) -> int:
    """Polls the origin's access log until it holds `expected` lines."""
    count = _origin_log_count()
    for _ in range(40):
        if count >= expected:
            break
        time.sleep(0.25)
        count = _origin_log_count()
    return count


@pytest.mark.nginx_only
class TestInternallyRedirectedRequests:
    """Requests nginx redirects internally are served by the server itself.

    The tests that count the origin's access-log lines must not run in
    parallel with anything else that reaches that origin.
    """

    def _dl(self, client: PageSpeedClient, test_root: str, variant: str):
        url = f"{test_root}/redirected_dl/site.css"
        return client.get(url, headers={"X-Variant": variant})

    def _assert_left_to_the_server(
        self,
        fetch: Callable[[], object],
        stats_snapshot: Callable[[], Dict[str, int]],
        marker: str,
        lookups: Optional[bool],
    ):
        """Repeated requests are answered as the server has the resource.

        The body never changes and nothing is inserted into the in-place
        cache. `lookups` states what is known about in-place lookups: False
        when the request is redirected before in-place optimization sees it
        (no lookup at all), True when its first pass is an ordinary request
        (a lookup happens, which also proves the counters are live), None
        when the order of the two is the server's business.
        """
        before = settled_stats(stats_snapshot, [INSERTED, NOT_IN_CACHE])
        for name in (INSERTED, NOT_IN_CACHE):
            assert name in before, f"statistic {name} is missing"
        for _ in range(6):
            response = fetch()
            assert_http_status(response, 200)
            assert marker in response.text, (
                f"expected the resource with {marker!r}, got: {response.text[:80]!r}"
            )
            assert UNOPTIMIZED in response.text, (
                "an internally redirected request must be answered as the "
                "server has the resource"
            )
            time.sleep(0.5)
        after = stats_snapshot()
        assert after[INSERTED] == before[INSERTED], (
            f"{INSERTED} moved from {before[INSERTED]} to {after[INSERTED]}: "
            f"an internally redirected request was recorded"
        )
        if lookups is False:
            assert after[NOT_IN_CACHE] == before[NOT_IN_CACHE], (
                f"{NOT_IN_CACHE} moved from {before[NOT_IN_CACHE]} to "
                f"{after[NOT_IN_CACHE]}: an internally redirected request "
                f"was looked up"
            )
        elif lookups is True:
            assert after[NOT_IN_CACHE] > before[NOT_IN_CACHE], (
                f"{NOT_IN_CACHE} stayed at {before[NOT_IN_CACHE]}: the first "
                f"pass of these requests is an ordinary in-place lookup, so "
                f"the counters are not being read"
            )

    @pytest.mark.requires_module
    def test_headers_reach_the_client_cold_and_warm(
        self,
        client: PageSpeedClient,
        test_root: str,
        flush_cache: Callable[[], None],
    ):
        flush_cache()
        for _ in range(3):
            # The first iteration is the cold pass.
            response = self._dl(client, test_root, "a")
            assert_http_status(response, 200)
            cache_control = response.header("Cache-Control")
            assert "max-age=600" in cache_control, (
                f"the origin's Cache-Control must reach the client, "
                f"got: {cache_control!r}"
            )
            assert response.header("Set-Cookie"), (
                "the origin's Set-Cookie must reach the client"
            )
            assert response.header("Content-Disposition") == "attachment", (
                "the origin's Content-Disposition must reach the client"
            )
            assert response.header("Content-Type") == "text/css; charset=utf-8", (
                f"the origin's Content-Type must reach the client, got: "
                f"{response.header('Content-Type')!r}"
            )
            time.sleep(0.5)

    @pytest.mark.requires_module
    def test_each_request_gets_its_own_file(
        self,
        client: PageSpeedClient,
        test_root: str,
        flush_cache: Callable[[], None],
    ):
        flush_cache()
        for _ in range(4):
            self._dl(client, test_root, "a")
        response_b = self._dl(client, test_root, "b")
        assert_contains(response_b, "variant-b")
        response_a = self._dl(client, test_root, "a")
        assert_contains(response_a, "variant-a")

    @pytest.mark.requires_module
    def test_origin_is_consulted_on_every_request(
        self,
        client: PageSpeedClient,
        test_root: str,
        flush_cache: Callable[[], None],
    ):
        flush_cache()
        before = _origin_log_count()
        for _ in range(5):
            self._dl(client, test_root, "a")
        consulted = _wait_for_origin_log_count(before + 5) - before
        assert consulted == 5, (
            f"the origin must be consulted on every request; "
            f"consulted {consulted} times for 5 requests"
        )

    @pytest.mark.requires_module
    def test_head_is_answered_by_the_server_too(
        self,
        client: PageSpeedClient,
        test_root: str,
        flush_cache: Callable[[], None],
    ):
        flush_cache()
        url = f"{test_root}/redirected_dl/site.css"
        before = _origin_log_count()
        for _ in range(3):
            conn = http.client.HTTPConnection(client.host, client.port, timeout=30.0)
            try:
                conn.request("HEAD", url, headers={"X-Variant": "a"})
                response = conn.getresponse()
                response.read()
                assert response.status == 200, f"expected 200, got {response.status}"
                assert "max-age=600" in (response.getheader("Cache-Control") or "")
            finally:
                conn.close()
        consulted = _wait_for_origin_log_count(before + 3) - before
        assert consulted == 3, (
            f"the origin must be consulted on every HEAD; "
            f"consulted {consulted} times for 3 requests"
        )

    @pytest.mark.requires_module
    def test_redirected_request_is_never_recorded(
        self,
        client: PageSpeedClient,
        test_root: str,
        stats_snapshot: Callable[[], Dict[str, int]],
        flush_cache: Callable[[], None],
    ):
        flush_cache()
        self._assert_left_to_the_server(
            lambda: self._dl(client, test_root, "a"),
            stats_snapshot,
            "variant-a",
            lookups=True,
        )

    @pytest.mark.requires_module
    def test_chained_redirect_is_never_recorded(
        self,
        client: PageSpeedClient,
        test_root: str,
        stats_snapshot: Callable[[], Dict[str, int]],
        flush_cache: Callable[[], None],
    ):
        """A redirect target that is itself rewritten stays with the server."""
        flush_cache()
        self._assert_left_to_the_server(
            lambda: self._dl(client, test_root, "hop"),
            stats_snapshot,
            "variant-a",
            lookups=True,
        )

    @pytest.mark.requires_module
    def test_rewritten_resource_is_left_to_the_server(
        self,
        client: PageSpeedClient,
        test_root: str,
        stats_snapshot: Callable[[], Dict[str, int]],
        flush_cache: Callable[[], None],
    ):
        """A resource reached through a rewrite is served as the server has it."""
        flush_cache()
        url = f"{test_root}/redirected_rewrite/direct.css"
        self._assert_left_to_the_server(
            lambda: client.get(url),
            stats_snapshot,
            "direct",
            lookups=False,
        )

    @pytest.mark.requires_module
    def test_named_location_fallback_is_left_to_the_server(
        self,
        client: PageSpeedClient,
        test_root: str,
        stats_snapshot: Callable[[], Dict[str, int]],
        flush_cache: Callable[[], None],
    ):
        """A try_files fallback into a named location stays with the server."""
        flush_cache()
        url = f"{test_root}/redirected_named/named.css"
        self._assert_left_to_the_server(
            lambda: client.get(url),
            stats_snapshot,
            "named",
            lookups=None,
        )

    @pytest.mark.requires_module
    def test_direct_resource_still_optimized_in_place(
        self, client: PageSpeedClient, test_root: str
    ):
        """A plain resource (no redirect) is still optimized in place."""
        url = f"{test_root}/redirected/direct.css"
        response = client.fetch_until(
            url,
            condition=lambda r: UNOPTIMIZED not in r.text and "direct" in r.text,
            timeout=60.0,
        )
        assert_http_status(response, 200)


# Throwaway servers for the passes that follow an internal redirect. The
# script is outside the document root, so only the module can answer for it:
# through LoadFromFile for a .pagespeed. URL and through MapProxyDomain for a
# proxied path.
ADMITTED = "127.0.0.1"
REFUSED = "127.0.0.42"
SCRIPT = 'var widget_marker = "widget";\n'
BULLETIN = "<html><body><!-- bulletin -->turned away</body></html>\n"
PAGE = "<html><body><!-- comment -->page {name}</body></html>\n"
RESOURCE = "/widget.js.pagespeed.ce.0.js"
PROXIED = "/relay/widget.js"


def _free_port():
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


class _Instance:
    """A throwaway nginx with its own prefix, pid file, ports and error log."""

    def __init__(self):
        self.binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
        conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
        if not self.binary or not os.path.exists(conf):
            pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
        m = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
        self.module_line = m.group(0) if m else ""
        # World-readable, for a worker that runs as another user.
        self.dir = pathlib.Path(tempfile.mkdtemp(prefix="nginx-redirected-pass-"))
        self.dir.chmod(0o755)
        self.port = _free_port()
        self.files_port = _free_port()
        self.origin = f"http://127.0.0.1:{self.port}"
        self.files = self.dir / "files"
        for d in ("cache", "www", "www/dir", "files", "files/old", "files/quiet"):
            (self.dir / d).mkdir()
            (self.dir / d).chmod(0o777 if d == "cache" else 0o755)
        for name, text in (
            ("files/widget.js", SCRIPT),
            ("files/old/widget.js", SCRIPT),
            ("files/quiet/widget.js", SCRIPT),
            ("www/turned-away.html", BULLETIN),
            ("www/spare.html", PAGE.format(name="spare")),
            ("www/dir/index.html", PAGE.format(name="index")),
        ):
            (self.dir / name).write_text(text)
            (self.dir / name).chmod(0o644)
        self.log = self.dir / "error.log"
        self.conf = self.dir / "nginx.conf"

    def configure(self, server_lines):
        server = "\n    ".join(
            [
                f'pagespeed LoadFromFile "{self.origin}/" "{self.files}/";',
                f'pagespeed MapProxyDomain "{self.origin}/relay" '
                f'"http://127.0.0.1:{self.files_port}/";',
            ]
            + list(server_lines)
        )
        self.conf.write_text(
            f"""{self.module_line}
worker_processes 1;
pid {self.dir}/nginx.pid;
error_log {self.log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  client_body_temp_path {self.dir}/body;
  proxy_temp_path {self.dir}/proxy;
  types {{ application/javascript js; text/html html; }}
  pagespeed FileCachePath {self.dir}/cache;
  server {{
    listen 127.0.0.1:{self.port};
    root {self.dir}/www;
    pagespeed on;
    pagespeed RewriteLevel PassThrough;
    pagespeed EnableFilters remove_comments;
    {server}
  }}
  server {{
    listen 127.0.0.1:{self.files_port};
    root {self.files};
    pagespeed off;
  }}
}}
"""
        )
        return self

    def args(self):
        return ["-p", str(self.dir), "-e", str(self.log), "-c", str(self.conf)]

    def start(self):
        r = subprocess.run(
            [self.binary] + self.args(),
            capture_output=True,
            text=True,
            timeout=60,
        )
        assert r.returncode == 0, r.stderr + self.log_text()
        deadline = time.time() + 30
        while True:
            with socket.socket() as s:
                if s.connect_ex(("127.0.0.1", self.port)) == 0:
                    break
            assert time.time() < deadline, "nginx did not start\n" + self.log_text()
            time.sleep(0.1)
        return self

    def log_text(self):
        return self.log.read_text() if self.log.exists() else ""

    def get(self, client_address, path, method="GET"):
        conn = http.client.HTTPConnection(
            "127.0.0.1", self.port, timeout=30, source_address=(client_address, 0)
        )
        try:
            conn.request(method, path)
            response = conn.getresponse()
            return response.status, response.read().decode()
        finally:
            conn.close()

    def stop(self):
        """Stops the server; signals only a verified master process."""
        pid_file = self.dir / "nginx.pid"
        if pid_file.exists():
            subprocess.run(
                [self.binary, "-s", "stop"] + self.args(),
                capture_output=True,
                timeout=30,
            )
            deadline = time.time() + 10
            while pid_file.exists() and time.time() < deadline:
                time.sleep(0.1)
            try:
                pid = int(pid_file.read_text().strip())
                exe = os.path.realpath(f"/proc/{pid}/exe")
            except (OSError, ValueError):
                pid, exe = 0, ""
            if pid > 1 and exe == os.path.realpath(self.binary):
                try:
                    os.kill(pid, signal.SIGTERM)
                except OSError:
                    pass
        shutil.rmtree(self.dir, ignore_errors=True)


@pytest.fixture
def instance():
    inst = _Instance()
    yield inst
    inst.stop()


# How the client is turned away, and where error_page sends it.
TURN_AWAY = {
    "deny": ["deny 127.0.0.42;", "allow all;"],
    "deny-recursive": ["deny 127.0.0.42;", "allow all;", "recursive_error_pages on;"],
    "return-recursive": [
        "recursive_error_pages on;",
        "location / { return 403; }",
        "location ^~ /relay/ { return 403; }",
    ],
}
TARGETS = {
    "uri": [
        "error_page 403 = /turned-away.html;",
        "location = /turned-away.html { allow all; }",
    ],
    "named": [
        "error_page 403 = @elsewhere;",
        "location @elsewhere { allow all; rewrite ^ /turned-away.html break; }",
    ],
}


@pytest.mark.nginx_only
@pytest.mark.requires_module
class TestModuleUrlsOnRedirectedPasses:
    """The module answers its own URLs only on the request line's pass."""

    @pytest.mark.parametrize("target", sorted(TARGETS))
    @pytest.mark.parametrize("how", sorted(TURN_AWAY))
    def test_refused_client_gets_the_error_page(self, instance, how, target):
        """A refused client gets the error page, not the module's answer."""
        instance.configure(TURN_AWAY[how] + TARGETS[target]).start()
        admitted = how.startswith("deny")
        # Cold, then with the script in the cache for the admitted client.
        for _ in range(2):
            for path in (RESOURCE, PROXIED):
                status, body = instance.get(REFUSED, path)
                assert "widget" not in body, (path, status, body, instance.log_text())
                assert "turned away" in body, (path, status, body)
                if admitted:
                    assert instance.get(ADMITTED, path) == (200, SCRIPT), (
                        path,
                        instance.log_text(),
                    )

    def test_refused_cache_purge_is_not_carried_out(self, instance):
        """A refused client's cache purge is not carried out."""
        instance.configure(
            [
                "pagespeed EnableCachePurge on;",
                "pagespeed PurgeMethod PURGE;",
                "error_page 403 = @elsewhere;",
                "location / { limit_except GET HEAD { allow 127.0.0.1; deny all; } }",
                "location @elsewhere { rewrite ^ /turned-away.html break; }",
            ]
        ).start()
        status, body = instance.get(REFUSED, "/*", method="PURGE")
        assert "Purge successful" not in body, (status, body, instance.log_text())
        status, body = instance.get(ADMITTED, "/*", method="PURGE")
        assert status == 200 and "Purge successful" in body, (status, body)

    def test_rewritten_request_is_still_answered(self, instance):
        """A rewrite in the rewrite phases keeps the module's answer."""
        instance.configure(
            [
                "location ^~ /old/ { rewrite ^/old/(.*)$ /new/$1 last; }",
                "location ^~ /new/ { }",
                "location ^~ /relay/ { rewrite ^ $uri break; }",
            ]
        ).start()
        for path in ("/old" + RESOURCE, RESOURCE, PROXIED):
            assert instance.get(ADMITTED, path) == (200, SCRIPT), (
                path,
                instance.log_text(),
            )

    def test_try_files_index_and_named_locations_keep_working(self, instance):
        """Module URLs are answered and redirected pages still rewritten."""
        instance.configure(
            [
                "index index.html;",
                "location / { try_files $uri $uri/ @spare; }",
                "location @spare { rewrite ^ /spare.html break; }",
            ]
        ).start()
        # The module answers before try_files, on the request line's pass.
        for path in (RESOURCE, PROXIED):
            assert instance.get(ADMITTED, path) == (200, SCRIPT), (
                path,
                instance.log_text(),
            )
        # Pages reached through index and a named location are HTML like
        # any other: still rewritten.
        for path, name in (("/dir/", "index"), ("/absent", "spare")):
            status, body = instance.get(ADMITTED, path)
            assert status == 200 and f"page {name}" in body, (path, status, body)
            assert "comment" not in body, (path, body, instance.log_text())


# A location with the module off that passes requests on to the server's
# fallback, where the module is on.
QUIET_RESOURCE = "/quiet" + RESOURCE
FALLBACK = {
    "try_files": "try_files $uri @spare;",
    "error_page": "error_page 404 = @spare;",
}


@pytest.mark.nginx_only
@pytest.mark.requires_module
class TestUpgradeNoteConfigurations:
    """The configurations the upgrade notes describe, before and after."""

    @pytest.mark.parametrize("fallback", sorted(FALLBACK))
    def test_off_location_passes_resources_to_the_fallback(self, instance, fallback):
        """Under pagespeed off, a resource URL gets the fallback's response."""
        instance.configure(
            [
                f"location ^~ /quiet/ {{ pagespeed off; {FALLBACK[fallback]} }}",
                "location @spare { rewrite ^ /spare.html break; }",
            ]
        ).start()
        status, body = instance.get(ADMITTED, QUIET_RESOURCE)
        assert "widget" not in body, (status, body, instance.log_text())
        assert "page spare" in body, (status, body)

    @pytest.mark.parametrize("fallback", sorted(FALLBACK))
    def test_standby_location_serves_resources(self, instance, fallback):
        """Under pagespeed standby, the module serves the resource itself."""
        instance.configure(
            [
                f"location ^~ /quiet/ {{ pagespeed standby; {FALLBACK[fallback]} }}",
                "location @spare { rewrite ^ /spare.html break; }",
            ]
        ).start()
        assert instance.get(ADMITTED, QUIET_RESOURCE) == (200, SCRIPT), (
            instance.log_text()
        )

    def test_return_routing_answers_from_the_named_location(self, instance):
        """A return routed to a named location answers module URLs there."""
        instance.configure(
            [
                "error_page 418 = @spare;",
                "location / { return 418; }",
                "location @spare { rewrite ^ /spare.html break; }",
            ]
        ).start()
        for path in (RESOURCE, PROXIED):
            status, body = instance.get(ADMITTED, path)
            assert "widget" not in body, (path, status, body, instance.log_text())
            assert "page spare" in body, (path, status, body)

    def test_return_routing_with_exempt_module_urls_serves_them(self, instance):
        """Module URLs exempted from the return are served by the module."""
        instance.configure(
            [
                "error_page 418 = @spare;",
                "location / { return 418; }",
                'location ~ "\\.pagespeed\\." { }',
                "location ^~ /relay/ { }",
                "location @spare { rewrite ^ /spare.html break; }",
            ]
        ).start()
        for path in (RESOURCE, PROXIED):
            assert instance.get(ADMITTED, path) == (200, SCRIPT), (
                path,
                instance.log_text(),
            )
        status, body = instance.get(ADMITTED, "/page")
        assert "page spare" in body, (status, body)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
