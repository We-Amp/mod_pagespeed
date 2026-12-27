#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""An animated PNG is served byte for byte: any other output would be a still image."""

import re

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_http_status,
    require_status_ok,
)

_DIR = "image_rewriting"
# Without inline_images, so that a rewritten image has a URL of its own.
_FILTERS = (
    "recompress_images,convert_to_webp_lossless,resize_images,"
    "rewrite_css,rewrite_style_attributes"
)
_HEADERS = {"Accept": "text/html,image/avif,image/webp,*/*"}


class TestAnimatedPng:
    """An animated PNG of two frames, next to a PNG that is not animated."""

    def test_page_keeps_the_original(self, client: PageSpeedClient, test_root: str):
        """Only the other image on the page is replaced."""
        page = f"{test_root}/{_DIR}/animated_png.html?PageSpeedFilters={_FILTERS}"
        response = client.fetch_until(
            page,
            condition=lambda r: re.search(r"Cuppa\.png\.pagespeed\.ic\.", r.text)
            is not None,
            timeout=60.0,
            headers=_HEADERS,
        )
        assert_http_status(response, 200)
        assert "animated.png.pagespeed" not in response.text, response.text
        assert "data:image" not in response.text, response.text
        assert response.text.count("animated.png") == 3, response.text

    # The server optimizes the image before it answers a request for one of its
    # own URLs, so nothing has to be waited for.
    @pytest.mark.parametrize("prefix", ["x", "24x24x"])
    @pytest.mark.parametrize("extension", ["png", "webp"])
    def test_rewritten_url_answers_with_the_original(
        self, client: PageSpeedClient, test_root: str, prefix: str, extension: str
    ):
        """Neither recompressed, resized nor converted."""
        root = f"{test_root}/{_DIR}"
        original = client.get(f"{root}/animated.png?PageSpeed=off", headers=_HEADERS)
        require_status_ok(original, "original")
        assert b"acTL" in original.body, "the test image is not animated"

        response = client.get(
            f"{root}/{prefix}animated.png.pagespeed.ic.0.{extension}",
            headers=_HEADERS,
        )
        assert_http_status(response, 200)
        assert response.body == original.body


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
