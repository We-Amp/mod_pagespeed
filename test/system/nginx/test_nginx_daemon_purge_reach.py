#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx daemon lane: an admin purge reaches the optimizer's copies of files.

run_nginx_tests.sh runs four servers in front of the optimizer worker, all
proxying to an origin this file starts (PAGESPEED_DAEMON_PURGE_ORIGIN_PORT),
so a case sets the bytes, the delay and the caching headers of what it
fetches. Their access log (PAGESPEED_DAEMON_PURGE_LOG) names the server
process that answered each request marked with X-Lane-Probe; nginx runs
PAGESPEED_NGINX_WORKER_PROCESSES of them.

  * daemon-purge.example.com, on the main port, keeps the HTML cache off;
  * daemon-purge-variants.example.com, on the main port, serves variants;
  * the default server and *.daemon-purge-wild.example.test share the
    listener PAGESPEED_DAEMON_PURGE_PORT.

It checks that

  * after a URL purge, no server process answers with the copies the
    optimizer kept from before it, on a host with the HTML cache off, on a
    host at serve-variants on a non-default port, on a default server for a
    host it does not name and on a wildcard server, the last two purged from
    the global console;
  * a response still in flight when its URL is purged is not stored;
  * after a purge of everything, the first request for a file is not
    answered from the optimizer's cache, and once the optimizer has restamped
    an unchanged file it is served optimized again, with the same bytes and
    without being optimized again; a file whose origin bytes changed is never
    answered with its old optimized bytes again.

The other server processes learn of a purge within CacheFlushPollIntervalSec
(1 s in this lane); the cases wait a full second past that before they look.
Needs the lane fixture daemon_arm (PAGESPEED_DAEMON_LANE=1 or require).
"""

import json
import os
import pathlib
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import quote

import pytest

from pagespeed_test_framework.client import PageSpeedClient

pytestmark = [
    pytest.mark.timeout(600),
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("daemon_arm"),
]

OFF_HOST = "daemon-purge.example.com"
VARIANTS_HOST = "daemon-purge-variants.example.com"
WILD_SUFFIX = "daemon-purge-wild.example.test"
ADMIN = "/pagespeed_admin"
GLOBAL_ADMIN = "/pagespeed_global_admin"
XHR = {"X-Requested-With": "XMLHttpRequest"}
# CacheFlushPollIntervalSec in this lane, and a full second on top of it.
FOLLOW_S = 2.0
# How long the optimizer has to keep a copy of a file.
OPTIMIZE_DEADLINE_S = 120.0
# How many requests the cases spread over the server processes after a purge.
SAMPLES = 40
PHOTO = (pathlib.Path(__file__).resolve().parents[3]
         / "install" / "mod_pagespeed_example" / "images" / "Puzzle.jpg")
IMAGE_HEADERS = {
    "Accept": "image/webp,*/*",
    "User-Agent": ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
                   "(KHTML, like Gecko) Chrome/130.0 Safari/537.36"),
}


def _env_port(name: str) -> int:
    value = os.environ.get(name, "")
    if not value.isdigit():
        pytest.fail(f"lane fixture daemon_arm is provided but {name} is not set")
    return int(value)


def _css(marker: str) -> bytes:
    """A stylesheet the optimizer minifies onto one line; `marker` is in it."""
    return (f"/* {marker} */\n.{marker} {{\n    color: #ff0000;\n}}\n\n"
            f".{marker}-b {{\n    background: white;\n}}\n").encode()


class _Origin:
    """What the origin answers, per path, and the requests it holds."""

    def __init__(self):
        self.lock = threading.Lock()
        self.files = {}
        self.holds = {}
        self.arrived = {}

    def set(self, path, body, content_type="text/css"):
        with self.lock:
            self.files[path] = (body, content_type)

    def hold(self, path):
        """Hold the next request for `path` until release(path)."""
        with self.lock:
            self.holds[path] = threading.Event()
            self.arrived[path] = threading.Event()
        return self.arrived[path]

    def release(self, path):
        with self.lock:
            held = self.holds.pop(path, None)
        if held:
            held.set()


ORIGIN = _Origin()


class _OriginHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.0"

    def do_GET(self):  # noqa: N802 (http.server's name)
        path = self.path.split("?", 1)[0]
        with ORIGIN.lock:
            entry = ORIGIN.files.get(path)
            held = ORIGIN.holds.get(path)
            arrived = ORIGIN.arrived.get(path)
        if held is not None:
            arrived.set()
            held.wait(60)
        if entry is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        body, content_type = entry
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "public, max-age=600")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass


@pytest.fixture(scope="module", autouse=True)
def origin():
    server = ThreadingHTTPServer(
        ("127.0.0.1", _env_port("PAGESPEED_DAEMON_PURGE_ORIGIN_PORT")), _OriginHandler)
    server.daemon_threads = True
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    yield ORIGIN
    server.shutdown()
    server.server_close()


@pytest.fixture(scope="module")
def main(server_config) -> PageSpeedClient:
    return PageSpeedClient(server_config.host, server_config.port)


@pytest.fixture(scope="module")
def listener(server_config) -> PageSpeedClient:
    return PageSpeedClient(server_config.host, _env_port("PAGESPEED_DAEMON_PURGE_PORT"))


@pytest.fixture(scope="module")
def api() -> PageSpeedClient:
    value = os.environ.get("PAGESPEED_DAEMON_API", "")
    host, _, port = value.rpartition(":")
    if not host or not port.isdigit():
        pytest.fail(f"PAGESPEED_DAEMON_API must be host:port, got {value!r}")
    return PageSpeedClient(host, int(port))


@pytest.fixture(scope="module")
def workers() -> int:
    value = os.environ.get("PAGESPEED_NGINX_WORKER_PROCESSES", "")
    if not value.isdigit() or int(value) < 2:
        pytest.skip(f"needs two or more nginx worker processes, got {value!r}")
    return int(value)


def _unique(name: str) -> str:
    return f"/purge-reach/{uuid.uuid4().hex[:12]}/{name}"


def _from_cache(response) -> bool:
    """Answered from the optimizer's cache: the cache's Age header."""
    return response.status == 200 and response.header("Age") != ""


def _minified(response, marker: str) -> bool:
    text = response.text
    return _from_cache(response) and marker in text and "\n" not in text.strip()


def _optimized_image(response) -> bool:
    return _from_cache(response) and "ps-" in response.header("ETag")


def _summary(response) -> tuple:
    return (response.status, response.header("Age"), response.header("ETag"),
            response.text[:120])


def _processes(probes) -> dict:
    """The server process that answered each probe, from the access log."""
    path = os.environ.get("PAGESPEED_DAEMON_PURGE_LOG", "")
    if not path:
        pytest.fail("lane fixture daemon_arm is provided but PAGESPEED_DAEMON_PURGE_LOG is not set")
    found = {}
    with open(path) as log:
        for line in log:
            pid, _, probe = line.strip().partition(" ")
            if probe in probes:
                found[probe] = pid
    return found


def _host_header(host: str, port: int) -> str:
    return host if port == 80 else f"{host}:{port}"


def _admin_purge(client, host, target, global_console=False) -> dict:
    admin = GLOBAL_ADMIN if global_console else ADMIN
    response = client.post(f"{admin}/cache?purge={quote(target, safe='')}",
                           headers={**XHR, "Host": host, "Content-Length": "0"})
    assert response.status == 200, (target, response.status, response.text[:300])
    reply = json.loads(response.text)
    assert reply.get("success") is True, reply
    return reply


def _record_css(client, host, path, marker) -> bytes:
    """Fetch until the optimizer's minified copy of `path` is served."""
    response = client.fetch_until(
        path, condition=lambda r: _minified(r, marker), timeout=OPTIMIZE_DEADLINE_S,
        headers={"Host": host}, detail_fn=lambda r: repr(_summary(r)))
    return response.body


def _assert_never_old(client, host, path, old_marker, workers, new_marker=None):
    """Spread requests over the server processes; none is answered with the
    bytes from before the purge, and every process answers at least once."""
    run = uuid.uuid4().hex[:8]
    probes = []
    seen = {}
    deadline = time.time() + 60
    count = 0
    while count < SAMPLES or (len(seen) < workers and time.time() < deadline):
        probe = f"{run}-{count}"
        probes.append(probe)
        response = client.get(path, headers={"Host": host, "X-Lane-Probe": probe})
        count += 1
        assert response.status == 200, _summary(response)
        assert old_marker not in response.text, (
            f"request {count} after the purge was answered with the bytes from "
            f"before it: {_summary(response)}")
        if new_marker is not None:
            assert new_marker in response.text, _summary(response)
        if count % 10 == 0 or count >= SAMPLES:
            seen = {}
            for pid in _processes(set(probes)).values():
                seen[pid] = seen.get(pid, 0) + 1
    assert len(seen) >= workers, f"not every server process answered: {seen}"


def _purge_url_case(client, host, port, workers, global_console=False):
    """Store a minified copy, change the origin, purge the URL, and check no
    process answers with the old bytes.  The client names the port in Host,
    as a browser does on a port other than the scheme's default, so the
    file's key and the purged URL name it."""
    host = _host_header(host, port)
    path = _unique("style.css")
    old, new = f"old{uuid.uuid4().hex[:8]}", f"new{uuid.uuid4().hex[:8]}"
    ORIGIN.set(path, _css(old))
    _record_css(client, host, path, old)
    ORIGIN.set(path, _css(new))
    target = path
    if global_console:
        target = f"http://{host}{path}"
    reply = _admin_purge(client, host, target, global_console=global_console)
    assert reply.get("optimizer_cache") == "cleared", reply
    time.sleep(FOLLOW_S)
    first = client.get(path, headers={"Host": host})
    assert not _from_cache(first), _summary(first)
    assert new in first.text, _summary(first)
    _assert_never_old(client, host, path, old, workers, new_marker=new)
    # The new bytes are optimized and served from the cache again.
    _record_css(client, host, path, new)


def test_a_url_purge_clears_the_optimized_copy_on_every_server_process(
        main, server_config, workers):
    _purge_url_case(main, OFF_HOST, server_config.port, workers)


def test_a_url_purge_clears_the_optimized_copy_on_a_serve_variants_host(
        main, server_config, workers):
    # The test port is not the scheme's default, so the file's key names it.
    _purge_url_case(main, VARIANTS_HOST, server_config.port, workers)


def test_the_global_console_clears_a_default_servers_copy(listener, workers):
    host = f"unlisted-{uuid.uuid4().hex[:8]}.example.test"
    _purge_url_case(listener, host, listener.port, workers, global_console=True)


def test_the_global_console_clears_a_wildcard_servers_copy(listener, workers):
    host = f"w{uuid.uuid4().hex[:8]}.{WILD_SUFFIX}"
    _purge_url_case(listener, host, listener.port, workers, global_console=True)


def _held_fetch(client, host, path):
    """Start a request the origin holds; return (thread, result holder)."""
    arrived = ORIGIN.hold(path)
    result = {}

    def fetch():
        result["response"] = client.get(path, headers={"Host": host})

    thread = threading.Thread(target=fetch, daemon=True)
    thread.start()
    assert arrived.wait(30), "the origin never saw the held request"
    return thread, result


def _finish(thread, result, path, marker):
    ORIGIN.release(path)
    thread.join(60)
    response = result.get("response")
    assert response is not None and response.status == 200, result
    assert marker in response.text, _summary(response)


def test_a_response_in_flight_across_a_url_purge_is_not_stored(main):
    # Control: the same in-flight request without a purge is stored, and
    # how long it takes bounds the wait below.
    control = _unique("control.css")
    marker = f"ctl{uuid.uuid4().hex[:8]}"
    ORIGIN.set(control, _css(marker))
    thread, result = _held_fetch(main, OFF_HOST, control)
    time.sleep(1.2)
    _finish(thread, result, control, marker)
    start = time.time()
    main.fetch_until(control, condition=_from_cache, timeout=60,
                     headers={"Host": OFF_HOST}, interval=0.2)
    wait_s = max(3.0, 2 * (time.time() - start))

    path = _unique("inflight.css")
    marker = f"fly{uuid.uuid4().hex[:8]}"
    ORIGIN.set(path, _css(marker))
    thread, result = _held_fetch(main, OFF_HOST, path)
    time.sleep(0.2)
    _admin_purge(main, OFF_HOST, path)
    # Past the purge's second and the other processes' poll, so a stamp
    # taken when the response ends would be newer than the purge.
    time.sleep(1.2)
    _finish(thread, result, path, marker)
    time.sleep(wait_s)
    after = main.get(path, headers={"Host": OFF_HOST})
    assert after.status == 200, _summary(after)
    assert not _from_cache(after), (
        f"the response in flight across the purge was stored: {_summary(after)}")
    # The next request records it again.
    main.fetch_until(path, condition=_from_cache, timeout=60,
                     headers={"Host": OFF_HOST}, interval=0.2)


def _worker_stats(api) -> dict:
    response = api.get("/v1/stats")
    assert response.status == 200, (response.status, response.text[:200])
    return json.loads(response.text)


def _counts(stats) -> tuple:
    by_type = stats.get("by_type", {})
    return (by_type.get("css", {}).get("count", 0),
            by_type.get("image", {}).get("count", 0))


def _settled_counts(api, quiet_s=3.0, limit_s=120.0) -> tuple:
    """The optimizer's per-type optimization counts once they stop moving."""
    deadline = time.time() + limit_s
    last, since = _counts(_worker_stats(api)), time.time()
    while time.time() < deadline:
        time.sleep(0.5)
        now = _counts(_worker_stats(api))
        if now != last:
            last, since = now, time.time()
        elif time.time() - since >= quiet_s:
            return now
    pytest.fail(f"the optimizer kept optimizing: {last}")


def _restamped(api) -> int:
    return _worker_stats(api).get("origin_refresh", {}).get("unchanged_restamped", 0)


def test_a_purge_of_everything_clears_optimized_copies(main, api, workers):
    host = {"Host": OFF_HOST}
    image_headers = {**IMAGE_HEADERS, **host}
    css_path, image_path, changed_path = (
        _unique("same.css"), _unique("same.jpg"), _unique("changed.css"))
    same, old, new = (f"{tag}{uuid.uuid4().hex[:8]}" for tag in ("same", "old", "new"))
    ORIGIN.set(css_path, _css(same))
    ORIGIN.set(image_path, PHOTO.read_bytes(), "image/jpeg")
    ORIGIN.set(changed_path, _css(old))

    css_before = _record_css(main, OFF_HOST, css_path, same)
    _record_css(main, OFF_HOST, changed_path, old)
    image_before = main.fetch_until(
        image_path, condition=_optimized_image, timeout=OPTIMIZE_DEADLINE_S,
        headers=image_headers, detail_fn=lambda r: repr(_summary(r)[:4])).body
    counts_before = _settled_counts(api)
    restamped_before = _restamped(api)

    ORIGIN.set(changed_path, _css(new))
    reply = _admin_purge(main, OFF_HOST, "*", global_console=True)
    assert reply.get("optimizer_cache") == "cleared", reply
    time.sleep(FOLLOW_S)

    # The first request for each file is not answered from the cache.
    first_css = main.get(css_path, headers=host)
    first_image = main.get(image_path, headers=image_headers)
    assert not _from_cache(first_css), _summary(first_css)
    assert not _from_cache(first_image), _summary(first_image)[:4]
    _assert_never_old(main, OFF_HOST, changed_path, old, workers, new_marker=new)

    # Once the optimizer has restamped the unchanged files, they are served
    # optimized again, with the same bytes, and were not optimized again.
    deadline = time.time() + OPTIMIZE_DEADLINE_S
    while _restamped(api) < restamped_before + 2:
        assert time.time() < deadline, (
            f"the optimizer restamped {_restamped(api) - restamped_before} of 2 files")
        time.sleep(0.5)
    css_after = main.fetch_until(
        css_path, condition=lambda r: _minified(r, same), timeout=30,
        headers=host, detail_fn=lambda r: repr(_summary(r)))
    image_after = main.fetch_until(
        image_path, condition=_optimized_image, timeout=30,
        headers=image_headers, detail_fn=lambda r: repr(_summary(r)[:4]))
    assert css_after.body == css_before
    assert image_after.body == image_before
    css_count, image_count = _counts(_worker_stats(api))
    # The changed stylesheet is optimized once more; nothing else is.
    assert (css_count - counts_before[0], image_count - counts_before[1]) in (
        (0, 0), (1, 0)), (counts_before, (css_count, image_count))


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
