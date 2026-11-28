#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Apache: a .pagespeed. URL whose original no longer exists is a quiet 404.

Crawlers keep requesting .pagespeed. URLs whose originals were removed long
ago. Each such request used to log three warnings (the missing original, the
failed resource fetch and the resource_404_count line). It is an ordinary
404: it is still counted in resource_404_count, and nothing about it is
logged at warning level or above.
"""

import os
import subprocess

import pytest

from pagespeed_test_framework import PageSpeedClient, assert_http_status

MISSING = "no_such_original_for_404_test.png"
URL = f"/mod_pagespeed_example/{MISSING}.pagespeed.ce.0.png"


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


def _serious_lines_about(log_text: str, needle: str):
    return [
        line for line in log_text.splitlines()
        if needle in line and (":warn]" in line or ":error]" in line
                               or "[WARN]" in line or "[ERROR]" in line)
    ]


@pytest.mark.apache_only  # PAGESPEED_APACHE_ERROR_LOG is Apache's log path
class TestApacheMissingOriginal404:
    def test_missing_original_is_a_quiet_404(self, client: PageSpeedClient):
        before = len(_serious_lines_about(_read_error_log(), MISSING))

        response = client.get(URL)
        assert_http_status(response, 404)

        serious = _serious_lines_about(_read_error_log(), MISSING)[before:]
        assert not serious, f"warning-level lines for a missing original: {serious}"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
