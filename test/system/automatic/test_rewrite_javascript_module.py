#!/usr/bin/env python3
# Copyright 2026 We-Amp B.V.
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

"""Module-script rewriting tests.

These tests verify that rewrite_javascript minifies inline
<script type="module"> elements while preserving the module attribute and
import specifiers, that an external module keeps its src (browsers key
modules by URL, so a renamed entry would run twice), and that modules are
never combined or inlined.
"""

import pytest

from pagespeed_test_framework import (
    PageSpeedClient,
    assert_contains,
    assert_not_contains,
    assert_http_status,
)

BLOCKING_HEADERS = {"X-PSA-Blocking-Rewrite": "psatest"}

# The inline module's comment is gone once the filters have run.
INLINE_COMMENT_PATTERN = r"This comment will be removed"

ORIGINAL_MODULE_ELEMENT_PATTERN = (
    r'<script type=["\']?module["\']? '
    r'src=["\']?rewrite_javascript_module\.js["\']?>'
)


class TestRewriteJavascriptModule:
    """Tests for rewrite_javascript applied to module scripts."""

    def _fetch_rewritten_page(
        self, client: PageSpeedClient, example_root: str, filters: str
    ):
        url = (
            f"{example_root}/rewrite_javascript_module.html"
            f"?PageSpeedFilters={filters}"
        )
        return client.fetch_until_count(
            url,
            pattern=INLINE_COMMENT_PATTERN,
            expected_count=0,
            timeout=30.0,
            headers=BLOCKING_HEADERS,
        )

    def test_module_src_unchanged(
        self, client: PageSpeedClient, example_root: str
    ):
        """The external module keeps its original src and stays a module."""
        response = self._fetch_rewritten_page(
            client, example_root, "rewrite_javascript"
        )
        assert_http_status(response, 200)
        assert_contains(
            response,
            ORIGINAL_MODULE_ELEMENT_PATTERN,
            "External module should keep its original src",
        )
        assert_not_contains(response, r"\.pagespeed\.jm\.")

    def test_inline_module_minified(
        self, client: PageSpeedClient, example_root: str
    ):
        """The inline module is minified in place and stays a module."""
        response = self._fetch_rewritten_page(
            client, example_root, "rewrite_javascript"
        )
        assert_http_status(response, 200)
        assert_contains(
            response,
            r'<script type=["\']?module["\']?>',
            "Inline module should keep type=module",
        )
        assert_contains(
            response,
            r"'\./rewrite_javascript_module_util\.js'",
            "Inline module import specifier should survive minification",
        )

    def test_module_not_combined_or_inlined(
        self, client: PageSpeedClient, example_root: str
    ):
        """Modules survive combine_javascript and inline_javascript."""
        response = self._fetch_rewritten_page(
            client,
            example_root,
            "combine_javascript,inline_javascript,rewrite_javascript",
        )
        assert_http_status(response, 200)
        # Not combined: no eval-trigger rewrite of any module element.
        assert_not_contains(response, r"eval\(mod_pagespeed_")
        assert_not_contains(response, r"\.pagespeed\.jc\.")
        # Not inlined: the external module element keeps its src.
        assert_contains(
            response,
            ORIGINAL_MODULE_ELEMENT_PATTERN,
            "External module element should keep type=module and src",
        )


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
