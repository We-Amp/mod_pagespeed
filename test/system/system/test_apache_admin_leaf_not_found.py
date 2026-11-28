#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Apache: an admin-handler URL leaf with no handler configured is a 404.

The module takes requests whose last path segment names one of its admin
handlers (mod_pagespeed_statistics, pagespeed_console, ...) off the
filesystem before the handler phase. Where no SetHandler applies to that
path, nothing of the module's answers the request, and httpd's core handler
used to try the empty filename: a 403 plus a "(14)Bad address ... AH00132:
file permissions deny server access: (null)" error line. It is now a plain
404, with no such line.

The lane configures the statistics handler at /mod_pagespeed_statistics only,
so the same leaf one directory down has no handler.
"""

import os
import subprocess

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

UNHANDLED_LEAVES = [
    "/mod_pagespeed_example/mod_pagespeed_statistics",
    "/mod_pagespeed_example/pagespeed_console",
    "/mod_pagespeed_example/mod_pagespeed_message?x=1",
]

CORE_FILE_ERROR = "AH00132"


def _read_error_log() -> str:
    # Same helper as test_apache_static_asset_route.py; test modules are not
    # imported as library code.
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    try:
        with open(path, "rb") as f:
            return f.read().decode("utf-8", "replace")
    except OSError:
        out = subprocess.run(["sudo", "-n", "cat", path], capture_output=True)
        if out.returncode != 0:
            pytest.fail(f"cannot read {path}: {out.stderr!r}")
        return out.stdout.decode("utf-8", "replace")


@pytest.mark.apache_only  # PAGESPEED_APACHE_ERROR_LOG is Apache's log path
class TestApacheAdminLeafNotFound:
    @pytest.mark.parametrize("path", UNHANDLED_LEAVES)
    def test_unhandled_admin_leaf_is_not_found(self, client: PageSpeedClient, path):
        before = _read_error_log().count(CORE_FILE_ERROR)
        response = client.get(path)
        assert_http_status(response, 404)
        after = _read_error_log().count(CORE_FILE_ERROR)
        assert after == before, (
            f"GET {path} logged {after - before} core {CORE_FILE_ERROR} line(s)"
        )

    def test_configured_statistics_handler_still_answers(self, client: PageSpeedClient):
        response = client.get("/mod_pagespeed_statistics")
        assert_http_status(response, 200)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
