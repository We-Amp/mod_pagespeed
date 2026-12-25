#!/usr/bin/env python3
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

"""The admin handlers answer where the configuration has the module on.

The handler paths are set in the http block, so every server block has them.
nginx only: on Apache a <Location> block chooses these handlers.
"""

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

HANDLER_PATHS = [
    pytest.param("/pagespeed_statistics", id="statistics"),
    pytest.param("/pagespeed_global_statistics", id="global-statistics"),
    pytest.param("/pagespeed_console", id="console"),
    pytest.param("/pagespeed_admin/", id="admin"),
    pytest.param("/pagespeed_admin/config", id="admin-config"),
    pytest.param("/pagespeed_global_admin/", id="global-admin"),
]

pytestmark = [
    pytest.mark.nginx_only,
    pytest.mark.requires_secondary,
    pytest.mark.requires_fixture("secondary_vhosts"),
]


@pytest.mark.parametrize("path", HANDLER_PATHS)
@pytest.mark.parametrize(
    "host",
    ["pagespeed-on.example.com", "psoff-dir-on.example.com"],
    ids=["on", "on-in-location"],
)
def test_answers_where_the_module_is_on(vhost_client, host, path):
    client: PageSpeedClient = vhost_client(host)
    assert_http_status(client.get(path), 200)


@pytest.mark.parametrize("path", HANDLER_PATHS)
@pytest.mark.parametrize(
    "host",
    ["pagespeed-off.example.com", "pagespeed-unplugged.example.com"],
    ids=["off", "unplugged"],
)
def test_is_not_there_where_the_module_is_off(vhost_client, host, path):
    client: PageSpeedClient = vhost_client(host)
    assert_http_status(client.get(path), 404)


def test_purge_method(vhost_client):
    """nginx's own answer to an unknown method, and the module's."""
    path = "/mod_pagespeed_example/collapse_whitespace.html"
    turned_off = vhost_client("pagespeed-off.example.com").purge(path)
    assert_http_status(turned_off, 405)
    turned_on = vhost_client("psoff-dir-on.example.com").purge(path)
    assert_http_status(turned_on, 200)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
