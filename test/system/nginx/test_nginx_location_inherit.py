#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""nginx location-inheritance tests.

``pagespeed`` directives set on a location must also apply inside the
location's nested locations and its ``if`` blocks when those carry no
directives of their own: nginx's configuration merge walks nested blocks
with the enclosing location as their parent, and the module now inherits
the parent's settings there instead of falling back to the server's.

The lane's nginx.conf provisions the fixture (run_nginx_tests.sh,
generate_nginx_config): an enclosing location with ``pagespeed off`` at
/mod_pagespeed_test/location_inherit/, a nested regex location covering
its nested/ subtree and an ``if`` block that matches ?ps_if=1, neither
with pagespeed directives. Everything under the enclosing location must
come back unoptimized and without an X-Page-Speed header, while the
server rewrites pages elsewhere.

A location's ``pagespeed off`` or ``pagespeed EnableRewriting off`` is set by
configuration only: a request's PageSpeed option (query parameter, request
header or cookie) cannot turn the module back on there, and a request's ``unplugged`` cannot switch the module
off for resources it serves elsewhere.
"""

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_not_contains,
    require_status_ok,
)


def _assert_passes_through(response, what: str) -> None:
    """The response must be a pass-through: no module header, no rewriting."""
    page_speed = response.header("X-Page-Speed")
    assert not page_speed, (
        f"{what} must not carry an X-Page-Speed header, got: {page_speed!r}")
    # The pattern is a regex: escape the dots, or "_pagespeed_" in the
    # fixture's own /mod_pagespeed_test/ URLs would match.
    assert_not_contains(response.text, r"\.pagespeed\.",
                        f"{what} must not be rewritten")


@pytest.mark.nginx_only
class TestLocationInherit:
    # Plain gets: with the location settings off the module declines the
    # request early, so there is nothing asynchronous to wait for.
    #
    # The first and last tests are controls: the first proves the fixture
    # itself is off (so the inheritance cases cannot pass vacuously), the
    # last proves the server optimizes outside the location.

    def test_enclosing_location_is_off(self, client: PageSpeedClient,
                                       test_root: str):
        """Control: the enclosing location itself runs pagespeed off."""
        response = require_status_ok(
            client.get(f"{test_root}/location_inherit/page.html"),
            "enclosing location")
        _assert_passes_through(response, "the enclosing location")

    def test_enable_rewriting_off_location_is_off(
            self, client: PageSpeedClient, test_root: str):
        """Control: pagespeed EnableRewriting off also leaves pages alone."""
        response = require_status_ok(
            client.get(
                f"{test_root}/location_enable_rewriting_off/page.html"),
            "EnableRewriting off location")
        _assert_passes_through(response, "the EnableRewriting off location")

    def test_nested_location_inherits(self, client: PageSpeedClient,
                                      test_root: str):
        """A nested location without directives inherits the enclosing off."""
        response = require_status_ok(
            client.get(f"{test_root}/location_inherit/nested/page.html"),
            "nested location")
        _assert_passes_through(response, "the nested location")

    def test_if_block_inherits(self, client: PageSpeedClient,
                               test_root: str):
        """An if block without directives inherits the enclosing off."""
        response = require_status_ok(
            client.get(f"{test_root}/location_inherit/page.html?ps_if=1"),
            "if block")
        _assert_passes_through(response, "the if block")

    @pytest.mark.parametrize("location", ["location_inherit",
                                          "location_enable_rewriting_off"])
    @pytest.mark.parametrize("channel", ["query", "header", "cookie"])
    def test_request_cannot_turn_the_location_back_on(
            self, client: PageSpeedClient, test_root: str, channel: str,
            location: str):
        """PageSpeed=on in the request does not override the location's off.

        Both forms of off are covered: ``pagespeed off`` and
        ``pagespeed EnableRewriting off``.
        """
        page = f"{test_root}/{location}/page.html"
        if channel == "query":
            response = client.get(f"{page}?PageSpeed=on")
        elif channel == "header":
            response = client.get(page, headers={"PageSpeed": "on"})
        else:
            response = client.get(page, headers={"Cookie": "PageSpeed=on"})
        _assert_passes_through(require_status_ok(response, channel),
                               f"the location with PageSpeed=on ({channel})")

    def test_request_cannot_serve_resources_in_the_location(
            self, client: PageSpeedClient, test_root: str):
        """A .pagespeed. URL under the off location stays unanswered."""
        response = client.get(f"{test_root}/location_inherit/"
                              "styles.css.pagespeed.cf.0.css?PageSpeed=on")
        assert response.status == 404, (
            f"expected 404 under the off location, got {response.status}")

    @pytest.mark.parametrize("channel", ["header", "cookie"])
    def test_request_unplugged_still_serves_resources(
            self, client: PageSpeedClient, example_root: str, channel: str):
        """A request's unplugged acts as off: .pagespeed. URLs still serve."""
        url = f"{example_root}/rewrite_javascript.js.pagespeed.jm.0.js"
        headers = ({"PageSpeed": "unplugged"} if channel == "header" else
                   {"Cookie": "PageSpeed=unplugged"})
        require_status_ok(client.get(url, headers=headers),
                          f"resource with PageSpeed=unplugged ({channel})")

    def test_server_optimizes_elsewhere(self, client: PageSpeedClient,
                                        example_root: str):
        """Control: outside the location the server still optimizes."""
        # Rewriting a resource URL needs the resource in the cache, so poll
        # instead of trusting the first fetch (earlier tests may or may not
        # have warmed it).
        response = client.fetch_until_contains(
            f"{example_root}/extend_cache.html"
            "?PageSpeedFilters=extend_cache_images",
            pattern=r"\.pagespeed\.",
            timeout=30.0)
        require_status_ok(response, "server control page")
        assert response.header("X-Page-Speed"), (
            "the server must answer with an X-Page-Speed header outside "
            "the location")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
