#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""nginx daemon lane: image variants served from the optimizer's cache.

An image served from the optimizer worker's cache is chosen by the format in
Accept, the device class in User-Agent and the density hints in Sec-CH-DPR and
Save-Data. This checks, on the wire under nginx with the worker running, that

  * each request class (a desktop that accepts WebP, a desktop that does not,
    a phone, a Save-Data client and a Sec-CH-DPR client) gets its own variant;
  * every response served from the cache, the stored original and the variants
    alike, names Accept, Save-Data, User-Agent and Sec-CH-DPR in Vary;
  * the 304 and the HEAD of a variant carry the same Vary as its 200;
  * the second fetch of a variant is answered from the cache again (same
    validator, the cache's Age header, and the daemon-served image counter
    moves while the fall-through counter does not);
  * each such fetch adds the photo's size and the variant's size to
    ipro_daemon_served_image_original_bytes and ..._optimized_bytes, and to
    no other size variable, while a conditional request, a HEAD and a range
    request add nothing;
  * a stylesheet names none of the device headers.

The cases fetch their own copy of the photo (lane-1.jpg ... lane-N.jpg,
written by run_nginx_tests.sh), purged through the worker's management API
(PAGESPEED_DAEMON_API) first, so the stored original is seen from the cache
before any variant of that copy exists; a copy whose first cache answer is
already a variant is set aside for the next one.

Needs the lane fixtures rule_packs and daemon_arm (the daemon.example.com
server with its worker running, PAGESPEED_DAEMON_LANE=1 or require); other
lanes skip it.
"""

import json
import os
import time

import pytest

from pagespeed_test_framework import VhostClient, require_status_ok
from pagespeed_test_framework.client import PageSpeedClient

# The module fixture "served" waits up to 30 s for the first cache answer and
# up to WORKER_DEADLINE_S for the variants; the first test to use it pays that.
pytestmark = [
    pytest.mark.timeout(600),
    pytest.mark.nginx_only,
    pytest.mark.requires_fixture("rule_packs", "daemon_arm"),
]

HOST = "daemon.example.com"
# The copies of the photo run_nginx_tests.sh writes for these cases.
IMAGE_COPIES = [f"/daemon_lane/lane-{n}.jpg" for n in range(1, 6)]
# How long a copy has for its first answer from the cache.
FIRST_ANSWER_DEADLINE_S = 30.0
CSS_PATH = "/daemon_lane/lane.css"
# The desktop-no-webp class needs the worker to keep a re-encoded JPEG of the
# photo; a worker pin that declines it shows up here as a settle timeout.
# The worker searches for the smallest acceptable encoding, which takes a while.
WORKER_DEADLINE_S = 240.0
DESKTOP_UA = (
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/130.0 Safari/537.36"
)
MOBILE_UA = (
    "Mozilla/5.0 (Linux; Android 14; Pixel 8) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/130.0 Mobile Safari/537.36"
)
WEBP = "image/webp,*/*"
JPEG_ONLY = "image/jpeg"
SELECTION_VARY = {"accept", "save-data", "user-agent", "sec-ch-dpr"}
DEVICE_HEADERS = {"user-agent", "save-data", "sec-ch-dpr"}
# The ETag of a variant the worker built; the stored original keeps the
# origin's own validator.
VARIANT_ETAG_MARK = 'ps-'

# The sizes of optimized responses answered from the optimizer's cache, and
# of those the server optimized itself.
CACHE_SIZE_VARS = [
    f"ipro_daemon_served_{kind}_{side}_bytes"
    for kind in ("image", "css", "js")
    for side in ("original", "optimized")
]
OWN_SIZE_VARS = [
    f"{kind}_served_{side}_bytes"
    for kind in ("image", "css", "javascript")
    for side in ("original", "optimized")
]

CLIENTS = {
    "desktop": {"Accept": WEBP, "User-Agent": DESKTOP_UA},
    "desktop-no-webp": {"Accept": JPEG_ONLY, "User-Agent": DESKTOP_UA},
    "phone": {"Accept": WEBP, "User-Agent": MOBILE_UA},
    "save-data": {"Accept": WEBP, "User-Agent": DESKTOP_UA, "Save-Data": "on"},
    "sec-ch-dpr": {"Accept": WEBP, "User-Agent": DESKTOP_UA, "Sec-CH-DPR": "2"},
}


def _vary_tokens(response) -> set:
    return {
        t.strip().lower()
        for value in response.header_values("Vary")
        for t in value.split(",")
        if t.strip()
    }


def _is_variant(response) -> bool:
    return response.status == 200 and VARIANT_ETAG_MARK in response.header("ETag")


def _summary(seen) -> list:
    return [(name, r.header("Age"), r.header("ETag")) for name, r in seen]


def _daemon_counters(site, server_config) -> dict:
    stats = site.get_statistics(stats_path=server_config.stats_path, disable_pagespeed=False)
    return {k: v for k, v in sorted(stats.items()) if k.startswith("ipro_daemon")}


def _moved(before, after, names) -> dict:
    """The named variables that changed, with how much."""
    return {n: after.get(n, 0) - before.get(n, 0) for n in names if after.get(n, 0) != before.get(n, 0)}


def _origin_size(seen) -> int:
    """The photo's size: the length of the stored original the cache served."""
    originals = [r for _, r in seen if r.status == 200 and VARIANT_ETAG_MARK not in r.header("ETag")]
    assert originals, f"no stored original was served from the cache: {_summary(seen)}"
    return len(originals[0].body)


@pytest.fixture(scope="module")
def site(server_config) -> VhostClient:
    raw = os.environ.get("PAGESPEED_RULE_PACKS_PORT")
    if not raw:
        pytest.fail("lane fixture rule_packs is provided but PAGESPEED_RULE_PACKS_PORT is not set")
    return VhostClient(HOST, proxy_host=server_config.host, proxy_port=int(raw))


@pytest.fixture(scope="module")
def api() -> PageSpeedClient:
    value = os.environ.get("PAGESPEED_DAEMON_API", "")
    host, _, port = value.rpartition(":")
    if not host or not port.isdigit():
        pytest.fail(f"PAGESPEED_DAEMON_API must be host:port, got {value!r}")
    return PageSpeedClient(host, int(port))


def _purge(api, path):
    response = api.post(
        "/v1/cache/purge",
        data=json.dumps({"url": path, "hostname": HOST}),
        # The API's guard for state-changing requests.
        headers={"Content-Type": "application/json", "X-Requested-With": "XMLHttpRequest"},
    )
    # A 403 for a host the worker was never notified for: it holds nothing
    # for that host to purge.
    never_served = response.status == 403 and "never served" in response.text
    assert response.status == 200 or never_served, (path, response.status, response.text)


def _first_cache_answer(site, path, seen):
    """Fetch `path` as every request class until the cache answers one."""
    deadline = time.time() + FIRST_ANSWER_DEADLINE_S
    while time.time() < deadline:
        for name, headers in CLIENTS.items():
            response = site.get(path, headers=headers)
            require_status_ok(response, f"{HOST}{path} ({name})")
            if response.header("Age"):
                seen.append((name, response))
                return response
        time.sleep(0.02)
    return None


@pytest.fixture(scope="module")
def served(site, api, server_config):
    """The copy of the photo the cases use, the settled variant of each request
    class, and every response on the way there that the cache answered (the
    stored original first).

    The copy is purged and fetched once, which records it; its first answer
    from the cache must be the stored original, or the next copy is tried.
    The worker builds a general variant first and the class-specific ones
    (phone, Save-Data, Sec-CH-DPR) later, so a class has settled once its
    variant differs from every other class's.
    """
    tried = {}
    for path in IMAGE_COPIES:
        _purge(api, path)
        recorded = site.get(path, headers=CLIENTS["desktop"])
        require_status_ok(recorded, f"{HOST}{path} (record)")
        seen = []
        if recorded.header("Age"):
            seen.append(("desktop", recorded))
            first = recorded
        else:
            first = _first_cache_answer(site, path, seen)
        tried[path] = _summary(seen)
        if first is not None and not _is_variant(first):
            break
    else:
        pytest.fail(
            f"no copy was answered from the cache with its stored original before a variant: {tried}; "
            f"counters: {_daemon_counters(site, server_config)}"
        )
    variants = {}
    deadline = time.time() + WORKER_DEADLINE_S
    while True:
        for name, headers in CLIENTS.items():
            response = site.get(path, headers=headers)
            require_status_ok(response, f"{HOST}{path} ({name})")
            if response.header("Age"):
                seen.append((name, response))
            if _is_variant(response):
                variants[name] = response
        etags = [r.header("ETag") for r in variants.values()]
        if len(variants) == len(CLIENTS) and len(set(etags)) == len(etags):
            return path, variants, seen
        if time.time() >= deadline:
            pytest.fail(
                f"the request classes of {path} did not settle on distinct variants within {WORKER_DEADLINE_S}s; "
                f"etags: { {n: r.header('ETag') for n, r in variants.items()} }; "
                f"counters: {_daemon_counters(site, server_config)}"
            )
        time.sleep(2.0)


def test_each_request_class_gets_its_own_variant(served):
    _, variants, _ = served
    assert variants["desktop"].header("Content-Type") == "image/webp", dict(variants["desktop"].headers)
    assert variants["phone"].header("Content-Type") == "image/webp", dict(variants["phone"].headers)
    assert variants["desktop-no-webp"].header("Content-Type") == "image/jpeg", dict(
        variants["desktop-no-webp"].headers
    )
    etags = {name: r.header("ETag") for name, r in variants.items()}
    assert len(set(etags.values())) == len(etags), etags
    assert len({r.body for r in variants.values()}) >= 4, {n: len(r.body) for n, r in variants.items()}
    # The device and density hints change the bytes, not only the validator.
    assert len(variants["phone"].body) < len(variants["desktop"].body)
    assert len(variants["save-data"].body) < len(variants["desktop"].body)


def test_every_cache_served_response_names_the_selection_headers(site, server_config, served):
    path, variants, seen = served
    assert seen, "the cache answered nothing"
    originals = [(n, r) for n, r in seen if VARIANT_ETAG_MARK not in r.header("ETag")]
    assert originals, (
        f"no stored original of {path} was served from the cache before the variants existed; "
        f"the original-carries-the-selection-Vary case was not exercised; seen: {_summary(seen)}; "
        f"counters: {_daemon_counters(site, server_config)}"
    )
    for name, response in seen:
        assert SELECTION_VARY <= _vary_tokens(response), (name, dict(response.headers))
    for name, response in variants.items():
        assert SELECTION_VARY <= _vary_tokens(response), (name, dict(response.headers))


@pytest.mark.parametrize("name", list(CLIENTS))
def test_304_and_head_carry_the_vary_of_the_200(site, served, name):
    path, variants, _ = served
    headers = CLIENTS[name]
    variant = variants[name]
    tokens = _vary_tokens(variant)
    etag = variant.header("ETag")

    revalidated = site.get(path, headers={**headers, "If-None-Match": etag})
    assert revalidated.status == 304, (name, revalidated.status, dict(revalidated.headers))
    assert _vary_tokens(revalidated) == tokens, (name, dict(revalidated.headers))

    head = site.head(path, headers=headers)
    assert head.status == 200, (name, head.status, dict(head.headers))
    assert head.body == b"", (name, len(head.body))
    assert _vary_tokens(head) == tokens, (name, dict(head.headers))


@pytest.mark.parametrize("name", list(CLIENTS))
def test_second_fetch_is_served_from_the_cache(site, server_config, served, name):
    path, variants, _ = served
    first = variants[name]
    stats_path = server_config.stats_path

    def stats():
        return site.get_statistics(stats_path=stats_path, disable_pagespeed=False)

    before = stats()
    again = site.get(path, headers=CLIENTS[name])
    after = stats()

    require_status_ok(again, f"{HOST}{path} ({name})")
    assert again.header("ETag") == first.header("ETag"), (name, dict(again.headers))
    assert again.body == first.body, name
    assert again.header("Age"), (name, dict(again.headers))
    assert int(again.header("Age")) >= int(first.header("Age")), (name, dict(again.headers))
    assert not again.header("X-Page-Speed") and not again.header("X-Mod-Pagespeed"), dict(again.headers)
    assert after.get("ipro_daemon_served_image", 0) - before.get("ipro_daemon_served_image", 0) == 1, (
        name,
        before,
        after,
    )
    assert after.get("ipro_daemon_fallthrough", 0) == before.get("ipro_daemon_fallthrough", 0), name
    # The sizes of this one response: what the variant was made from, and the
    # bytes sent. An image is never sent compressed, so both are plain sizes.
    assert _moved(before, after, CACHE_SIZE_VARS) == {
        "ipro_daemon_served_image_original_bytes": _origin_size(served[2]),
        "ipro_daemon_served_image_optimized_bytes": len(again.body),
    }, (name, before, after)
    assert len(again.body) < _origin_size(served[2]), name
    # The server optimized nothing itself here.
    assert _moved(before, after, OWN_SIZE_VARS) == {}, (name, before, after)


@pytest.mark.parametrize("name", list(CLIENTS))
def test_requests_without_a_whole_body_add_no_sizes(site, server_config, served, name):
    path, variants, _ = served
    headers = CLIENTS[name]
    stats_path = server_config.stats_path

    def stats():
        return site.get_statistics(stats_path=stats_path, disable_pagespeed=False)

    before = stats()
    revalidated = site.get(path, headers={**headers, "If-None-Match": variants[name].header("ETag")})
    head = site.head(path, headers=headers)
    ranged = site.get(path, headers={**headers, "Range": "bytes=0-99"})
    after = stats()

    assert revalidated.status == 304, (name, revalidated.status)
    assert head.status == 200 and head.body == b"", (name, head.status, len(head.body))
    assert ranged.status == 206 and len(ranged.body) == 100, (name, ranged.status, len(ranged.body))
    # All three were answered from the cache, and none of them counts a size.
    assert after.get("ipro_daemon_served_image", 0) - before.get("ipro_daemon_served_image", 0) == 3, (
        name,
        before,
        after,
    )
    assert _moved(before, after, CACHE_SIZE_VARS + OWN_SIZE_VARS) == {}, (name, before, after)


def test_a_stylesheet_names_no_device_header(site):
    response = site.fetch_until(
        CSS_PATH,
        lambda r: r.status == 200 and bool(r.header("Age")),
        timeout=WORKER_DEADLINE_S,
        interval=1.0,
        detail_fn=lambda r: f"status={r.status} headers={dict(r.headers)}",
    )
    assert not _vary_tokens(response) & DEVICE_HEADERS, dict(response.headers)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
