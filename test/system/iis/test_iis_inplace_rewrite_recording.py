# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""IIS system test: a response URL Rewrite took from another file is not
recorded in place under the requested URL, and a URL without a query is
still recorded.

A URL Rewrite rule sends a request that carries a header to another file in
the same folder; the response carries no Vary.  In-place optimization does
not record that response under the URL the client asked for, so a client
without the header still gets the URL's own file, which is optimized in
place as before.

The test writes a web.config with the rule into the test site's
mod_pagespeed_test/ipro/variant/ folder for its own duration (removed on
every exit path). It is skipped when the URL Rewrite module is not
installed.

Environment variables (optional; defaults match the test setup created by
run_iis_tests.ps1):
    PAGESPEED_IIS_WEB_ROOT: the test site's root (C:\\inetpub\\pagespeed_test)
"""

import contextlib
import os
import random
import time

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

WEB_ROOT = os.environ.get("PAGESPEED_IIS_WEB_ROOT", r"C:\inetpub\pagespeed_test")
VARIANT_DIR = os.path.join(WEB_ROOT, "mod_pagespeed_test", "ipro", "variant")
REWRITE_DLL = os.path.join(
    os.environ.get("SystemRoot", r"C:\Windows"), "system32", "inetsrv", "rewrite.dll"
)
# ipro/variant/site.css as IIS serves it; optimized in place it is shorter.
VARIANT_SIZE = 41

WEB_CONFIG = """<?xml version="1.0" encoding="UTF-8"?>
<configuration>
  <system.webServer>
    <rewrite>
      <rules>
        <rule name="pagespeed-test-variant" stopProcessing="true">
          <match url="^site\\.css$" />
          <conditions>
            <add input="{HTTP_X_VARIANT}" pattern="^iis$" />
          </conditions>
          <action type="Rewrite" url="alt/site.css" appendQueryString="true" />
        </rule>
      </rules>
    </rewrite>
  </system.webServer>
</configuration>
"""


@contextlib.contextmanager
def _variant_rewrite_rule():
    if not os.path.exists(REWRITE_DLL):
        pytest.skip("the URL Rewrite module is not installed")
    if not os.path.isdir(VARIANT_DIR):
        pytest.skip(f"{VARIANT_DIR} not found")
    path = os.path.join(VARIANT_DIR, "web.config")
    try:
        with open(path, "w", encoding="utf-8", newline="") as handle:
            handle.write(WEB_CONFIG)
        # IIS reads a changed web.config on the next request.
        time.sleep(2)
        yield
    finally:
        with contextlib.suppress(OSError):
            os.remove(path)


@pytest.mark.iis_only
@pytest.mark.requires_module
def test_a_file_url_rewrite_chose_for_one_client_is_not_recorded(
    client: PageSpeedClient, test_root: str
):
    with _variant_rewrite_rule():
        token = random.randint(1, 1000000)
        url = f"{test_root}/ipro/variant/site.css?r={token}"
        other = {"X-Variant": "iis"}
        response = client.get(url, headers=other)
        assert_http_status(response, 200)
        assert b"variant-other" in response.body, (
            "the URL Rewrite rule did not apply", response.body)
        for _ in range(9):
            time.sleep(0.3)
            response = client.get(url, headers=other)
            assert_http_status(response, 200)
            assert b"variant-other" in response.body, response.body
        response = client.get(url)
        assert_http_status(response, 200)
        assert b"variant-plain" in response.body, response.body
        response = client.fetch_until(
            url,
            condition=lambda r: len(r.body) < VARIANT_SIZE,
            timeout=60.0,
        )
        assert_http_status(response, 200)
        assert b"variant-plain" in response.body, response.body


@pytest.mark.iis_only
@pytest.mark.requires_module
def test_a_url_without_a_query_is_still_recorded(
    client: PageSpeedClient, test_root: str
):
    """A stylesheet asked for without any query is recorded and optimized in
    place: the request's routed query is empty, and empty is kept apart from
    a query that was never read.  The file is new, so its entry can only come
    from this run."""
    if not os.path.isdir(VARIANT_DIR):
        pytest.skip(f"{VARIANT_DIR} not found")
    name = f"noquery-{random.randint(1, 1000000)}.css"
    path = os.path.join(VARIANT_DIR, name)
    with open(path, "w", encoding="ascii", newline="") as handle:
        handle.write(".variant-plain  {  color :  #336699 ;  }\n")
    try:
        url = f"{test_root}/ipro/variant/{name}"
        response = client.get(url)
        assert_http_status(response, 200)
        assert b"variant-plain" in response.body, response.body
        response = client.fetch_until(
            url,
            condition=lambda r: len(r.body) < VARIANT_SIZE,
            timeout=60.0,
        )
        assert_http_status(response, 200)
        assert b"variant-plain" in response.body, response.body
    finally:
        with contextlib.suppress(OSError):
            os.remove(path)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
