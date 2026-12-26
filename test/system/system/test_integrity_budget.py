#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The list of files that pages name with an integrity hash has a limit for
each site. A site past it is served as the origin sends it, and the other
sites of the same cache directory are still optimized."""

import os
import subprocess
import time

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework.client import PageSpeedClient, _read_timeout_multiplier

MANY = "integrity-many.example.test"
FEW = "integrity-few.example.test"
ORIGINAL = "{\n  color: #ff0000;\n}\n"
PAGES = 5  # Of 900 names each: together more than 4096, each less than 1000.
NAMES = 900


def _log(server_config) -> str:
    nginx = server_config.server_type == "nginx"
    path = os.environ.get(
        "PAGESPEED_NGINX_ERROR_LOG" if nginx else "PAGESPEED_APACHE_ERROR_LOG",
        "" if nginx else "/var/log/apache2/error.log",
    )
    assert path
    try:
        with open(path, "rb") as f:
            data = f.read()
    except PermissionError:
        data = subprocess.run(
            ["sudo", "-n", "cat", path], stdout=subprocess.PIPE, timeout=30, check=True
        ).stdout
    return data.decode("utf-8", errors="replace")


@pytest.mark.not_iis
@pytest.mark.not_envoy
@pytest.mark.timeout(300)
def test_a_site_past_its_limit_does_not_change_the_others(server_config):
    port = os.environ.get("PAGESPEED_SITE_PORT_A", "")
    if not port:
        pytest.skip("the lane runs no site listeners (PAGESPEED_SITE_PORT_A)")
    client = PageSpeedClient("127.0.0.1", int(port))

    def get(host, path, headers=None):
        response = client.get(path, headers=dict(headers or {}, Host=host))
        assert response.status == 200, (host, path, response.status)
        return response

    def optimize(host, path):
        client.fetch_until(
            path,
            condition=lambda r: r.status == 200 and "{color:red}" in r.text,
            headers={"Host": host},
        )

    for host in (MANY, FEW):
        for path in ("/style.css", "/plain.css"):
            optimize(host, path)
    assert "limit" not in "".join(
        line for line in _log(server_config).splitlines() if MANY in line)

    for page in range(1, PAGES + 1):
        get(MANY, f"/many{page}.html")
    # The site is past its limit now, so this name is not kept.
    get(MANY, "/named.html")
    for _ in range(20):
        assert ORIGINAL in get(MANY, "/style.css").text
        # Which name was not kept is not known, so no file is changed.
        assert ORIGINAL in get(MANY, "/plain.css").text
        for path in ("/style.css", "/plain.css"):
            response = get(FEW, path)
            assert "{color:red}" in response.text
            assert "Origin" not in (response.header("Vary") or "")

    # A file of another host. That site is asked with an Origin header.
    cross_origin = {"Origin": f"http://{MANY}", "Sec-Fetch-Site": "cross-site"}
    assert "{color:red}" in get(FEW, "/style.css", cross_origin).text
    get(MANY, "/other-host.html")
    for _ in range(20):
        response = get(FEW, "/style.css", cross_origin)
        assert ORIGINAL in response.text
        response = get(FEW, "/style.css")
        assert "{color:red}" in response.text
        assert "Origin" in (response.header("Vary") or ""), dict(response.headers)

    # Once each, whatever the number of processes.
    lines = [line for line in _log(server_config).splitlines() if f"{MANY} (cache" in line]
    assert len([line for line in lines if "more than 4096 files" in line]) == 1, lines
    assert len([line for line in lines if "of another host with an" in line]) == 1, lines
    assert len(lines) == 2, lines
    assert f"{FEW} (cache" not in _log(server_config)


@pytest.fixture
def provider(server_config):
    provided = {n.strip() for n in os.environ.get("PAGESPEED_LANE_FIXTURES", "").split(",")}
    if "daemon_html_conformance" not in provided:
        pytest.skip("lane fixture daemon_html_conformance not provided")
    port = conf.lane_port(server_config.server_type)
    if port == "iis":
        pytest.skip("the HTML cache of IIS answers with Markdown only")
    p = conf.load_provider(port, server_config) if port is not None else None
    if p is None:
        pytest.skip(f"no HTML cache conformance provider for the {server_config.server_type} lane")
    yield p
    p.close()


def _page(names) -> str:
    links = "".join(
        f'<link rel="preload" as="style" integrity="sha384-x" href="{name}">' for name in names)
    return f"<!doctype html><html><head>{links}</head><body><p>page</p></body></html>"


REFUSED = "integrity_pins_over_budget"
STALE = "daemon_html_served_stale_grace_html"
LIFETIME_S = 3


@pytest.mark.timeout(max(300, int(120 * _read_timeout_multiplier())))
def test_a_page_from_the_html_cache_is_read_again(provider):
    """What a page names must hold as long as the page is sent, so the names
    are read on every hit, also of a stale page, and also in a stored Link
    header."""
    live = {
        "mode": "serve-cached-html",
        "agent_optimize": True,
        "vhost": {"serve_scope": "all", "grace_s": 600},
        "origin": {
            "status": 200,
            "headers": [["Content-Type", "text/html; charset=utf-8"],
                        ["Cache-Control", f"max-age={LIFETIME_S}"]],
            "body_ref": "names",
        },
    }
    provider.setup("integrity-budget", live, {"names": _page([])})
    try:
        def view(path, status=200):
            """How far the counters moved, and whether the origin was asked."""
            provider.settle()
            before = provider.counters()
            asked = len(provider.origin_requests())
            # One process: each asks the origin once before it sends a stale page.
            response = provider.request(
                "GET", path, None, [("Accept", "text/html")], process="a")
            assert response.status == status, response
            provider.settle()
            after = provider.counters()
            moved = {name: after.get(name, 0) - before.get(name, 0)
                     for name in (REFUSED, conf.SERVED_HTML_COUNTER, STALE)}
            return moved, len(provider.origin_requests()) - asked

        for page in range(PAGES):
            provider.set_origin_body(_page(f"/{page}-{n}.css" for n in range(NAMES)))
            moved, _ = view(f"/many{page}")
            assert (moved[REFUSED] > 0) == (page == PAGES - 1), (page, moved)

        provider.set_origin_body(_page(["/late.css"]))
        with provider.origin.lock:
            provider.origin.headers = list(provider.origin.headers) + [
                ("Link", '</header.css>; rel=preload; as=style; integrity="sha384-x"')]
        stored_at = time.monotonic()
        assert view("/page") == ({REFUSED: 2, conf.SERVED_HTML_COUNTER: 0, STALE: 0}, 1)
        assert provider.stored_entry("/page", None) is not None
        assert view("/page") == ({REFUSED: 2, conf.SERVED_HTML_COUNTER: 1, STALE: 0}, 0)

        # The origin fails when the page has to be fetched again.
        time.sleep(max(0.0, stored_at + LIFETIME_S + 1.5 - time.monotonic()))
        with provider.origin.lock:
            provider.origin.status = 502
        _, asked = view("/page", status=502)
        assert asked == 1
        moved, asked = view("/page")
        assert (moved[REFUSED], moved[STALE], asked) == (2, 1, 0), moved
    finally:
        provider.teardown()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
