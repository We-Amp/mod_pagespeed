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

"""Stylesheets, scripts and images that are stored compressed, on a site
without the optimizer: at their own address, and in a page that links to them.

Every body is decoded by its own Content-Encoding, as a browser does.  The lane
has no brotli or zstd decoder, so there the body must be the stored file.
"""

import gzip
import re
import time
from pathlib import Path

import pytest

from pagespeed_test_framework import require_status_ok

DIR = "/mod_pagespeed_test/compressed_files"
SOURCE = Path(__file__).resolve().parents[3] / "install" / DIR.lstrip("/")
ACCEPTS = (None, "gzip", "gzip, deflate, br, zstd")
CODINGS = {".gz": "gzip", ".br": "br", ".zst": "zstd"}
LINK_RE = re.compile(rb'(?:href|src)="([^"]+)"')
INLINE_RE = re.compile(rb"<(style|script)(?![^>]*src=)[^>]*>(.*?)</\1>", re.S)

pytestmark = pytest.mark.skipif(not SOURCE.is_dir(), reason="needs the source tree")


def _get(client, path, accept):
    headers = {"Accept-Encoding": accept} if accept else {}
    response = client.get(path, headers=headers)
    require_status_ok(response, path)
    return response


def _assert_text(body, what):
    assert body, what
    binary = [byte for byte in body if byte < 9 or 13 < byte < 32 or byte == 127]
    assert not binary, f"{what}: binary where text belongs: {body[:40]!r}"


def _assert_readable(response, stored, what):
    """What the browser has after undoing Content-Encoding is the text."""
    coding = response.header("Content-Encoding")
    if coding in ("br", "zstd"):
        assert response.body == stored, f"{what}: says {coding}, other bytes"
        return
    assert coding in (None, "", "gzip"), what
    body = gzip.decompress(response.body) if coding == "gzip" else response.body
    _assert_text(body, what)


def _settled_page(client, page, filters, marker):
    """The page once the plain files in it are rewritten, and a little later."""
    url = f"{DIR}/{page}?PageSpeedFilters={filters}"
    deadline = time.time() + 20.0
    while True:
        body = _get(client, url, None).body
        if marker in body:
            break
        assert time.time() < deadline, body[:2000]
        time.sleep(0.3)
    for _ in range(6):
        time.sleep(0.3)
        body = _get(client, url, None).body
    return body


@pytest.mark.not_envoy
class TestCompressedFiles:
    @pytest.mark.parametrize(
        "name",
        [
            "named.css.gz",
            "named.js.gz",
            "named.css.br",
            "named.js.br",
            "named.svg.br",
            "named.css.zst",
            "named.js.zst",
            "unnamed-br.css",
            "unnamed-br.js",
        ],
    )
    def test_at_its_own_address(self, client, name):
        stored = (SOURCE / name).read_bytes()
        coding = CODINGS.get(Path(name).suffix, "br")
        for _ in range(8):
            for accept in ACCEPTS:
                response = _get(client, f"{DIR}/{name}", accept)
                assert response.header("Content-Encoding") == coding, dict(
                    response.headers
                )
                assert response.body == stored, f"{name} for {accept}"
            time.sleep(0.25)

    @pytest.mark.parametrize("page", ["index.html", "gzip.html"])
    def test_linked_from_a_rewritten_page(self, client, page):
        html = _settled_page(
            client,
            page,
            "rewrite_css,rewrite_javascript,extend_cache,resize_images",
            b"plain.css.pagespeed.",
        )
        links = [link.decode() for link in LINK_RE.findall(html)]
        names = [link.decode() for link in LINK_RE.findall((SOURCE / page).read_bytes())]
        assert len(links) == len(names), links
        for link, name in zip(links, names):
            stored = (SOURCE / name).read_bytes()
            path = re.sub("^https?://[^/]*", "", link)
            path = path if path.startswith("/") else f"{DIR}/{path}"
            for accept in ACCEPTS:
                what = f"{link} for {accept}"
                _assert_readable(_get(client, path, accept), stored, what)
                # The file itself, now that the module has fetched it.
                own = _get(client, f"{DIR}/{name}", accept)
                _assert_readable(own, stored, f"{name} for {accept}, linked")
        if page == "gzip.html":
            # Gzip is unpacked, so these are optimized like the plain ones.
            assert sum(".pagespeed." in link for link in links) == len(links), links

    @pytest.mark.parametrize("page", ["index.html", "gzip.html"])
    def test_inlined_in_a_page(self, client, page):
        html = _settled_page(
            client, page, "inline_css,inline_javascript", b"window.plain11"
        )
        for tag, body in INLINE_RE.findall(html):
            _assert_text(body, f"inline {tag.decode()}")
        if page == "gzip.html":
            assert b"window.packed11" in html, html[:2000]


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
