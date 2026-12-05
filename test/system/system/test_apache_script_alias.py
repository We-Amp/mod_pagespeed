#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Apache: requests under a ScriptAlias are answered by the script handler.

With the module on or off, a request under a ScriptAlias is answered by the
script handler: the script runs, or the request is answered as not found.
That holds for URLs that look like the module's own (a .pagespeed. resource
name, or a last path segment equal to one of its handler names), for every
method, and for requests carrying the module's own fetch marker. No server
process exits while the tests run.

The lane serves /mod_pagespeed_script_alias/ through a ScriptAlias, and the
same directory as /mod_pagespeed_script_alias_off/ with the module off
(setup_apache_test.sh).
"""

import os
import subprocess
import time

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

SCRIPT_ALIAS = "/mod_pagespeed_script_alias/"
SCRIPT_ALIAS_OFF = "/mod_pagespeed_script_alias_off/"

# Last path segments the module may claim as its handler names.
HANDLER_NAMES = (
    "pagespeed_admin",
    "pagespeed_console",
    "mod_pagespeed_statistics",
    "mod_pagespeed_global_statistics",
    "mod_pagespeed_message",
)

# A .pagespeed. resource name; nothing exists under it.
RESOURCE_NAME = "x.pagespeed.jm.0.js"


def _read_error_log() -> str:
    # Same helper as test_apache_admin_leaf_not_found.py; test modules are
    # not imported as library code.
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    try:
        with open(path, "rb") as f:
            return f.read().decode("utf-8", "replace")
    except OSError:
        out = subprocess.run(["sudo", "-n", "cat", path], capture_output=True)
        if out.returncode != 0:
            pytest.fail(f"cannot read {path}: {out.stderr!r}")
        return out.stdout.decode("utf-8", "replace")


def _child_exit_lines() -> int:
    return sum(1 for line in _read_error_log().splitlines() if "exit signal" in line)


@pytest.fixture(scope="class")
def no_child_exit():
    """Fails the class when a child process exit is logged during its tests."""
    before = _child_exit_lines()
    yield
    # The parent logs a child's exit when it reaps it, about once a second.
    time.sleep(1.5)
    assert _child_exit_lines() == before, "a child process exit was logged"


@pytest.mark.apache_only
@pytest.mark.usefixtures("no_child_exit")
class TestApacheScriptAliasKeepsFilename:
    @pytest.mark.parametrize("prefix", [SCRIPT_ALIAS, SCRIPT_ALIAS_OFF])
    def test_script_alias_runs_scripts(self, client: PageSpeedClient, prefix):
        response = client.get(prefix + "hello.cgi?ran")
        assert_http_status(response, 200)
        assert "script ran: ran" in response.text, response.text[:300]
        assert_http_status(client.get(prefix + "no_such_script"), 404)

    @pytest.mark.parametrize("prefix", [SCRIPT_ALIAS, SCRIPT_ALIAS_OFF])
    @pytest.mark.parametrize("name", HANDLER_NAMES)
    def test_handler_name_under_script_alias_is_not_found(
        self, client: PageSpeedClient, prefix, name
    ):
        assert_http_status(client.get(prefix + name), 404)

    @pytest.mark.parametrize("name", HANDLER_NAMES)
    def test_handler_name_as_path_info_is_answered(self, client: PageSpeedClient, name):
        assert_http_status(client.get(SCRIPT_ALIAS + "hello.cgi/" + name), 404)

    @pytest.mark.parametrize("prefix", [SCRIPT_ALIAS, SCRIPT_ALIAS_OFF])
    @pytest.mark.parametrize("method", ["POST", "PUT", "DELETE"])
    def test_resource_name_with_other_method_is_not_found(
        self, client: PageSpeedClient, prefix, method
    ):
        response = client._request(method, prefix + RESOURCE_NAME, body=b"x")
        assert_http_status(response, 404)

    @pytest.mark.parametrize("prefix", [SCRIPT_ALIAS, SCRIPT_ALIAS_OFF])
    def test_resource_name_with_own_fetch_marker_is_not_found(
        self, client: PageSpeedClient, prefix
    ):
        response = client.get(
            prefix + RESOURCE_NAME, headers={"User-Agent": "x mod_pagespeed"}
        )
        assert_http_status(response, 404)

    def test_passed_on_request_outside_script_alias_is_not_found(
        self, client: PageSpeedClient
    ):
        """The core handler answers a passed-on request as a missing file."""
        response = client.get(
            "/mod_pagespeed_example/" + RESOURCE_NAME,
            headers={"User-Agent": "x mod_pagespeed"},
        )
        assert_http_status(response, 404)

    def test_server_keeps_serving(self, client: PageSpeedClient):
        assert_http_status(client.get("/mod_pagespeed_example/index.html"), 200)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
