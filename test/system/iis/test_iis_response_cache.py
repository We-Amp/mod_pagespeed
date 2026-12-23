#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""What HTTP.sys keeps of a busy site.

HTTP.sys keeps a kernel copy of a static file that is requested often, and
answers later requests for the URL with it, without the module. A response the
module could have optimized must therefore never get there. Other files, and
sites the module leaves alone, keep IIS's caching.

The tests run on the server itself: they read `netsh http show cachestate`
and, for the sites the module leaves alone, add a site with appcmd.
"""

import os
import shutil
import socket
import subprocess
import threading
import time
import uuid
from pathlib import Path

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

EXAMPLE = "/mod_pagespeed_example"
APPCMD = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/inetsrv/appcmd.exe"

# IIS offers a file to HTTP.sys once it is requested twice within ten seconds.
BUSY_SECONDS = 3
BUSY_THREADS = 16
QUEUE_SECONDS = 60

pytestmark = pytest.mark.skipif(
    os.name != "nt" or not os.environ.get("PAGESPEED_HTTPS_HOST"),
    reason="needs full IIS on this machine (its HTTPS binding marks it)",
)


def _queued_requests() -> int:
    """The number of requests that wait in HTTP.sys for a worker process."""
    counter = r"\HTTP Service Request Queues(*)\CurrentQueueSize"
    command = f"((Get-Counter '{counter}').CounterSamples | Measure-Object CookedValue -Sum).Sum"
    done = subprocess.run(
        ["powershell", "-NoProfile", "-Command", command],
        capture_output=True,
        text=True,
        check=True,
        timeout=QUEUE_SECONDS,
    )
    return int(done.stdout)


def _keep_busy(host: str, port: int, paths: list[str]) -> list[str]:
    """Request the paths from many clients at once.

    Returns the paths HTTP.sys held right after that, as it can drop them at
    any time. Before that, it waits until the request queue is empty: while it
    is full, HTTP.sys answers 503 itself, also to a request of the test.
    """
    end = time.monotonic() + BUSY_SECONDS

    def client(offset: int) -> None:
        n = offset
        while time.monotonic() < end:
            path = paths[n % len(paths)]
            n += 1
            try:
                with socket.create_connection((host, port), timeout=10) as sock:
                    sock.sendall(
                        f"GET {path} HTTP/1.1\r\nHost: {host}:{port}\r\n\r\n".encode("ascii")
                    )
            except OSError:
                time.sleep(0.05)

    threads = [threading.Thread(target=client, args=(i,)) for i in range(BUSY_THREADS)]
    for thread in threads:
        thread.start()
    for thread in threads:
        thread.join()
    kept = [path for path in paths if _kept(path)]
    deadline = time.monotonic() + QUEUE_SECONDS
    while waiting := _queued_requests():
        assert time.monotonic() < deadline, (
            f"{waiting} requests still wait for IIS {QUEUE_SECONDS} s after the last one was sent"
        )
    return kept


def _kept(path: str) -> bool:
    """Whether HTTP.sys holds a response for the path, on any site."""
    state = subprocess.run(
        ["netsh", "http", "show", "cachestate"], capture_output=True, text=True, check=True
    ).stdout
    return any(line.strip().lower().endswith(path.lower()) for line in state.splitlines())


def _wait_kept(url_client: PageSpeedClient, path: str) -> bool:
    for _ in range(20):
        assert_http_status(url_client.get(path), 200)
        if _kept(path):
            return True
        time.sleep(0.2)
    return False


@pytest.fixture
def server(client: PageSpeedClient) -> tuple[str, int]:
    return os.environ.get("PAGESPEED_HOST", "localhost"), int(os.environ["PAGESPEED_PORT"])


class TestBusySite:
    def test_pages_still_go_through_the_module(self, client: PageSpeedClient, server):
        pages = [f"{EXAMPLE}/{name}" for name in ("index.html", "combine_css.html")]
        _keep_busy(*server, pages)
        for page in pages:
            for _ in range(5):
                response = client.get(page)
                assert_http_status(response, 200)
                assert response.header("X-Page-Speed") or response.header("X-Mod-Pagespeed"), (
                    f"{page} was answered without the module"
                )
            assert not _kept(page), f"HTTP.sys holds {page}"

    def test_optimizable_files_stay_out_of_the_cache(self, server):
        names = ("styles/big.css", "rewrite_javascript.js", "images/Cuppa.png")
        paths = [f"{EXAMPLE}/{name}" for name in names]
        assert _keep_busy(*server, paths) == []

    def test_other_files_keep_the_cache(self, client: PageSpeedClient, server):
        path = f"{EXAMPLE}/example.pdf"
        _keep_busy(*server, [path])
        assert _wait_kept(client, path)


@pytest.fixture
def make_site():
    """Adds a site with IIS's caching at its defaults and, unless the
    configuration is None, a pagespeed.config."""
    sites = []

    def make(configuration: str | None) -> PageSpeedClient:
        with socket.socket() as sock:  # A port nothing uses now.
            sock.bind(("", 0))
            port = sock.getsockname()[1]
        sites.append(_add_site(configuration, port))
        return PageSpeedClient(host="localhost", port=port)

    yield make
    for root in sites:
        subprocess.run([APPCMD, "delete", "site", root.name], capture_output=True)
        shutil.rmtree(root, ignore_errors=True)


def _add_site(configuration: str | None, port: int) -> Path:
    """Returns the root directory; the site is named after it."""
    root = Path(r"C:\inetpub") / f"response-cache-off-{uuid.uuid4().hex[:8]}"
    root.mkdir()
    # IIS_IUSRS: the worker process, which also keeps the site's cache here.
    subprocess.run(
        ["icacls", str(root), "/grant", "*S-1-5-32-568:(OI)(CI)M"],
        check=True,
        capture_output=True,
    )
    (root / "cache").mkdir()
    (root / "off-page.html").write_text("<html><body><p>plain</p></body></html>\n")
    (root / "off-style.css").write_text(".off { color: #ff0000; }\n")
    if configuration is not None:
        lines = [configuration, f"pagespeed FileCachePath {root}\\cache", ""]
        (root / "pagespeed.config").write_text("\n".join(lines))
    subprocess.run(
        [
            APPCMD, "add", "site", f"/name:{root.name}", f"/physicalPath:{root}",
            f"/bindings:http/*:{port}:",
        ],
        check=True,
        capture_output=True,
    )  # fmt: skip
    subprocess.run(
        [
            APPCMD, "set", "site", root.name,
            "/applicationDefaults.applicationPool:PageSpeedTestPool",
        ],
        check=True,
        capture_output=True,
    )  # fmt: skip
    subprocess.run([APPCMD, "start", "site", root.name], capture_output=True)
    return root


@pytest.mark.parametrize(
    "configuration, paths",
    [
        (None, ["/off-page.html", "/off-style.css"]),
        # A request can still turn the module on for a page, so only the
        # other files are IIS's own here.
        ("pagespeed off", ["/off-style.css"]),
    ],
    ids=["no-configuration", "off"],
)
def test_sites_the_module_leaves_alone_keep_the_cache(make_site, configuration, paths):
    site = make_site(configuration)
    for _ in range(20):
        if site.get(paths[0]).status == 200:
            break
        time.sleep(0.5)
    _keep_busy(site.host, site.port, paths)
    for path in paths:
        assert _wait_kept(site, path), path


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
