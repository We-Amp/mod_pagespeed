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

from __future__ import annotations

import ctypes
import html
import os
import re
import shutil
import socket
import subprocess
import threading
import time
import uuid
import warnings
from pathlib import Path

import pytest

from pagespeed_test_framework import PageSpeedClient, Response, assert_http_status

EXAMPLE = "/mod_pagespeed_example"
POOL_CONFIG = Path(r"C:\inetpub\temp\apppools\PageSpeedTestPool\PageSpeedTestPool.config")
APPCMD = Path(os.environ.get("SystemRoot", r"C:\Windows")) / "System32/inetsrv/appcmd.exe"

# IIS offers a file to HTTP.sys once it is requested twice within ten seconds.
BUSY_SECONDS = 3
BUSY_THREADS = 16
QUEUE_SECONDS = 60
SITE_SECONDS = 60
LEFT_OUT_SECONDS = 10
CONFIGURATION_CHANGES = 2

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


def _free_commit_mb() -> int:
    class Status(ctypes.Structure):
        _fields_ = [("length", ctypes.c_uint32), ("load", ctypes.c_uint32)] + [
            (name, ctypes.c_uint64)
            for name in ("phys", "free_phys", "commit", "free_commit", "virt", "free_virt", "ext")
        ]

    status = Status(length=ctypes.sizeof(Status))
    ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status))
    return status.free_commit // 2**20


def _iis_log(port: int, path: str) -> list[str]:
    """The last lines IIS logged for the path on the port, with the field names."""
    subprocess.run(["netsh", "http", "flush", "logbuffer"], capture_output=True, timeout=60)
    found = []
    logs = Path(os.environ.get("SystemDrive", "C:") + "/inetpub/logs/LogFiles")
    for log in logs.glob("W3SVC*/u_ex*.log"):
        lines = log.read_text("utf-8", "replace").splitlines()
        hits = [x for x in lines if f" {path} " in x and f" {port} " in x]
        if hits:
            found += [x for x in lines if x.startswith("#Fields")][-1:] + hits[-5:]
    return found


def _page(response: Response) -> str:
    """The text of an error page. IIS's own page for a request from the same
    machine names the module and the error code."""
    text = re.sub(r"<style.*?</style>|<[^>]+>", " ", response.text, flags=re.S)
    return " ".join(html.unescape(text).split())


def _assert_ok(url_client: PageSpeedClient, path: str, response: Response) -> None:
    """Fails with what IIS says about the answer; its log has the substatus."""
    if response.status == 200:
        return
    raise AssertionError(
        f"Expected HTTP 200, got {response.status} for {path}; "
        f"{_free_commit_mb()} MB can still be committed\n"
        f"Headers: {response.headers}\n"
        f"Page: {_page(response)[:4000]}\n"
        "Log:\n" + "\n".join(_iis_log(url_client.port, path))
    )


def _wait_kept(url_client: PageSpeedClient, path: str) -> bool:
    for _ in range(20):
        _assert_ok(url_client, path, url_client.get(path))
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
            f"/bindings:http/*:{port}:", "/serverAutoStart:false",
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
    # As in setup_iis_full.ps1: the start fails now and then on a busy machine.
    for _ in range(5):
        done = subprocess.run(
            [APPCMD, "start", "site", root.name], capture_output=True, text=True, errors="replace"
        )
        if done.returncode == 0:
            return root
        time.sleep(1)
    raise AssertionError(f"the site does not start: {done.stdout} {done.stderr}")


def _iis_not_ready(response: Response) -> bool:
    """Whether this looks like IIS's own error, for an error outside the
    module: its error page, or no body at all, and no header of the module.
    Without a body that is no proof, so the warning of _wait_until_iis_serves
    has the lines of IIS's log, whose substatus tells more."""
    page = _page(response)
    return (
        response.status == 500
        and (not response.body or "Detailed Error Information" in page)
        and not any(module in page for module in ("PageSpeedModule", "PageSpeedFinalView"))
        and not any("page" in name.lower() and "speed" in name.lower() for name in response.headers)
    )


def _left_out_by_iis(response: Response, port: int) -> bool:
    """Whether the worker process does not know the site, because IIS left it
    out of the configuration file it writes for the application pool."""
    signature = r"IIS Web Core\b.*Error Code 0x80070002\b.*Physical Path Logon Method"
    if not _iis_not_ready(response):
        return False
    # Without a page only the pool's file can tell.
    if response.body and not re.search(signature, _page(response), re.DOTALL):
        return False
    try:
        written = POOL_CONFIG.read_text(encoding="utf-8", errors="replace")
    except OSError:  # IIS is writing it.
        return False
    return "</configuration>" in written and f'"*:{port}:"' not in written


def _change_configuration() -> None:
    """Adds and removes a directory nothing uses: after any change IIS writes
    the configuration files of the pools again."""
    site = "PageSpeedTestSite"
    path = f"/unused-{uuid.uuid4().hex[:8]}"
    for command in (
        ["add", "vdir", f"/app.name:{site}/", f"/path:{path}", r"/physicalPath:C:\inetpub"],
        ["delete", "vdir", f"{site}{path}"],
    ):
        subprocess.run([APPCMD, *command], check=True, capture_output=True)


def _wait_until_iis_serves(url_client: PageSpeedClient, path: str) -> None:
    """IIS can answer 500 until its worker process knows the new site, also
    without the module. Only for the start of a site, and only for IIS's own
    errors: any other answer, and a 500 after this, is a failure.

    Now and then IIS leaves the new site out of the configuration of the pool,
    also without the module. Then the 500s last until the next configuration
    change, so this makes one that has no effect."""
    begin = failing_since = time.monotonic()
    changes = 0
    in_a_row = 0
    skipped = []
    while in_a_row < 3:
        response = url_client.get(path)
        if response.status == 200:
            in_a_row += 1
            failing_since = time.monotonic()
        else:
            in_a_row = 0
            if not _iis_not_ready(response) or time.monotonic() - begin > SITE_SECONDS:
                _assert_ok(url_client, path, response)
            skipped.append((time.monotonic() - begin, response))
            if (
                changes < CONFIGURATION_CHANGES
                and time.monotonic() - failing_since > LEFT_OUT_SECONDS
                and _left_out_by_iis(response, url_client.port)
            ):
                _change_configuration()
                changes += 1
                failing_since = time.monotonic()
        time.sleep(0.2)
    if skipped:
        seconds, last = skipped[-1]
        page = _page(last)
        if not last.body:
            log = _iis_log(url_client.port, path)
            page = "\n".join([f"no body; {last.headers}", *log])
        # A warning, because pytest shows it for a test that passes as well.
        warnings.warn(
            (
                f"IIS LEFT THE NEW SITE OUT of {POOL_CONFIG}; "
                f"{changes} other configuration change(s) needed. "
                if changes
                else ""
            )
            + f"IIS answered 500 to {len(skipped)} requests, the last after {seconds:.1f} s: "
            + page[max(page.find("Detailed Error Information"), 0) :][:2500],
            stacklevel=2,
        )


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
    _wait_until_iis_serves(site, paths[0])
    _keep_busy(site.host, site.port, paths)
    for path in paths:
        assert _wait_kept(site, path), path


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
