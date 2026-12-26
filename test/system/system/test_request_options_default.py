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

"""What a request may change by default, and with AllowAllRequestOptions.

By default a query parameter, request header or cookie may switch PageSpeed
off, disable filters and enable core filters.  A request to enable any other
filter is ignored, the page is served as usual, and the parameter is still
removed.  The test rigs allow every request option (AllowAllRequestOptions on)
except where they keep the default:

  request_options_default/  AllowAllRequestOptions off (Envoy: the
                            request-options-default.example.com host)
  request_options_allowed/  AllowAllRequestOptions on (the rig-wide setting)

Both directories hold the same page: no <head>, and one HTML comment.
"""

from typing import Dict, Optional

import pytest

from pagespeed_test_framework import (
    assert_contains,
    assert_not_contains,
    require_status_ok,
)

_DEFAULT_PAGE = "/mod_pagespeed_test/request_options_default/index.html"
_ALLOWED_PAGE = "/mod_pagespeed_test/request_options_allowed/index.html"
# Envoy selects options by host, not by path.
_ENVOY_DEFAULT_HOST = "request-options-default.example.com"
_COMMENT = r"request options probe comment"


def _get(client, server_config, page: str, query: str = "",
         headers: Optional[Dict[str, str]] = None):
    headers = dict(headers or {})
    if page == _DEFAULT_PAGE and server_config.server_type == "envoy":
        headers["Host"] = _ENVOY_DEFAULT_HOST
    url = f"{page}?{query}" if query else page
    return require_status_ok(client.get(url, headers=headers), url)


class TestRequestOptionsDefault:

    def test_non_core_filter_in_query_is_ignored(self, client, server_config):
        response = _get(client, server_config, _DEFAULT_PAGE,
                        "PageSpeedFilters=%2Bremove_comments")
        assert_contains(response.text, _COMMENT)

    def test_non_core_filter_in_header_is_ignored(self, client, server_config):
        response = _get(client, server_config, _DEFAULT_PAGE,
                        headers={"PageSpeedFilters": "+remove_comments"})
        assert_contains(response.text, _COMMENT)

    def test_disabling_a_filter_in_header_still_works(self, client,
                                                      server_config):
        # The header of the test above is read, not overlooked.
        response = _get(client, server_config, _DEFAULT_PAGE,
                        headers={"PageSpeedFilters": "-add_head"})
        assert_not_contains(response.text, r"<head")

    def test_disabling_a_filter_still_works(self, client, server_config):
        # add_head is a core filter, on in every rig.
        response = _get(client, server_config, _DEFAULT_PAGE)
        assert_contains(response.text, r"<head")
        response = _get(client, server_config, _DEFAULT_PAGE,
                        "PageSpeedFilters=-add_head")
        assert_not_contains(response.text, r"<head")

    def test_non_core_filter_applies_when_allowed(self, client, server_config):
        response = _get(client, server_config, _ALLOWED_PAGE,
                        "PageSpeedFilters=%2Bremove_comments")
        assert_not_contains(response.text, _COMMENT)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
