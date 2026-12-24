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

"""The admin handlers follow the configuration, not the request.

On a standby site a request may turn on the optimization of its own page. That
does not reach the admin handlers.
"""

import pytest

from nginx.test_nginx_admin_handler_state import HANDLER_PATHS
from pagespeed_test_framework import PageSpeedClient, assert_http_status

pytestmark = [
    pytest.mark.nginx_only,
    pytest.mark.requires_secondary,
    pytest.mark.requires_fixture("secondary_vhosts"),
]

_PATHS = [
    *HANDLER_PATHS,
    pytest.param("/ngx_pagespeed_message", id="messages"),
]
_HOSTS = ["pagespeed-standby.example.com", "pagespeed-off.example.com"]
_HOST_IDS = ["standby", "off"]
_SWITCHES = [
    pytest.param("", {}, id="plain"),
    pytest.param("PageSpeed=on", {}, id="query"),
    pytest.param("ModPagespeed=on", {}, id="old-query"),
    pytest.param("", {"PageSpeed": "on"}, id="header"),
]


@pytest.mark.parametrize(
    "host",
    ["pagespeed-on.example.com", "psoff-dir-on.example.com"],
    ids=["on", "on-in-location"],
)
def test_messages_answer_where_the_module_is_on(vhost_client, host):
    client: PageSpeedClient = vhost_client(host)
    assert_http_status(client.get("/ngx_pagespeed_message"), 200)


def _with_query(path, query):
    return path + ("?" + query if query else "")


@pytest.mark.parametrize("query,headers", _SWITCHES)
@pytest.mark.parametrize("path", _PATHS)
@pytest.mark.parametrize("host", _HOSTS, ids=_HOST_IDS)
def test_get(vhost_client, host, path, query, headers):
    client: PageSpeedClient = vhost_client(host)
    response = client.get(_with_query(path, query), headers=headers)
    assert_http_status(response, 404)


@pytest.mark.parametrize("query,headers", _SWITCHES)
@pytest.mark.parametrize(
    "path", ["/pagespeed_admin/cache", "/pagespeed_global_admin/cache"]
)
@pytest.mark.parametrize("host", _HOSTS, ids=_HOST_IDS)
def test_post(vhost_client, host, path, query, headers):
    client: PageSpeedClient = vhost_client(host)
    response = client.post(
        _with_query(path, query),
        headers={"X-Requested-With": "XMLHttpRequest", **headers},
    )
    # A location without a handler answers 405 to a POST for a missing file.
    assert response.status in (404, 405), response.status


@pytest.mark.parametrize("query,headers", _SWITCHES)
@pytest.mark.parametrize("host", _HOSTS, ids=_HOST_IDS)
def test_purge_method(vhost_client, host, query, headers):
    client: PageSpeedClient = vhost_client(host)
    path = "/mod_pagespeed_example/collapse_whitespace.html"
    response = client.purge(_with_query(path, query), headers=headers)
    assert_http_status(response, 405)


@pytest.mark.parametrize(
    "path",
    [
        "/pagespeed_admin/a.pagespeed.jm.0.js",
        "/pagespeed_admin/A.a.css.pagespeed.cf.0.css",
    ],
)
def test_name_of_an_optimized_file_below_the_admin_path(vhost_client, path):
    """Standby serves optimized files; under the admin path there are none."""
    client: PageSpeedClient = vhost_client("pagespeed-standby.example.com")
    assert_http_status(client.get(path), 404)


@pytest.mark.parametrize("query,headers", _SWITCHES[1:])
def test_pages_can_still_be_turned_on(vhost_client, query, headers):
    client: PageSpeedClient = vhost_client("pagespeed-standby.example.com")
    path = "/mod_pagespeed_example/collapse_whitespace.html"
    response = client.get(_with_query(path, query), headers=headers)
    assert_http_status(response, 200)
    assert response.header("X-Page-Speed")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
