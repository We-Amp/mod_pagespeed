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

"""Directives that steer the server's own fetches are refused in .htaccess.

ModPagespeedMapOriginDomain, ModPagespeedMapProxyDomain and
ModPagespeedCustomFetchHeader stay available in the configuration the
operator writes, but an .htaccess line with one of them makes Apache answer
500 for that directory, as for ModPagespeedLoadFromFile.  The same holds for
an ExperimentSpec with alternate_origin_domain=.

Four other directives have no effect in .htaccess, but a directory that has one
keeps working: the error log says once per server process what is ignored.
"""

import collections
import os
import re
import subprocess

import pytest

from pagespeed_test_framework import PageSpeedClient, require_status_ok

FIXTURE_DIRS = (
    "map_origin",
    "map_proxy",
    "custom_fetch_header",
    "experiment_alternate_origin",
)

IGNORED = (
    "ModPagespeedCacheFragment",
    "ModPagespeedDownstreamCachePurgeLocationPrefix",
    "ModPagespeedProxySuffix",
    "ModPagespeedRemoteConfigurationUrl",
)


def _ignored_lines() -> collections.Counter:
    """How often each server process logged that it ignores each directive."""
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    try:
        with open(path, "rb") as log:
            text = log.read().decode("utf-8", "replace")
    except OSError:
        out = subprocess.run(["sudo", "-n", "cat", path], capture_output=True)
        if out.returncode != 0:
            pytest.fail(f"cannot read {path}: {out.stderr!r}")
        text = out.stdout.decode("utf-8", "replace")
    return collections.Counter(
        re.findall(
            r"\[pid (\d+)[^\n]*?(ModPagespeed\w+) in \S*/server_wide/\.htaccess "
            r"line \d+ is ignored",
            text,
        )
    )


@pytest.mark.apache_only
@pytest.mark.requires_fixture("debug_conf_dirs")
class TestHtaccessFetchDirectives:
    @pytest.mark.parametrize("fixture_dir", FIXTURE_DIRS)
    def test_fetch_directive_in_htaccess_is_refused(
        self, client: PageSpeedClient, test_root: str, fixture_dir: str
    ):
        url = f"{test_root}/htaccess/fetch_directives/{fixture_dir}/plain.txt"
        response = client.get(url)
        assert response.status == 500, (
            f"{url}: expected 500 for a fetch directive in .htaccess, got "
            f"{response.status}: {response.text[:200]!r}"
        )

    def test_server_wide_directives_in_htaccess_are_ignored(
        self, client: PageSpeedClient, test_root: str
    ):
        url = f"{test_root}/htaccess/fetch_directives/server_wide/page.html"
        before = _ignored_lines()
        for _ in range(30):
            page = client.get(url)
            require_status_ok(page, "directory with the directives in .htaccess")
            # With a purge address set, the page keeps its own Cache-Control:
            # that is test_modify_caching_headers.py, which has the directive in
            # <Directory>.
            assert "max-age=3000" not in page.headers.get("Cache-Control", ""), (
                f"the purge address took effect: {dict(page.headers)}"
            )
        # The debug filter lists the options in effect. The first one is also
        # set in the .htaccess file, and shows that the list has those.
        debug = client.get(f"{url}?PageSpeedFilters=+debug").text
        assert re.search(r"JsInlineMaxBytes \(\w+\) 1234\b", debug), debug
        assert "RemoteConfigurationUrl" not in debug, debug

        lines = _ignored_lines()
        assert {name for _, name in lines} == set(IGNORED), lines
        # Lines of earlier tests can be of an earlier process with the same id.
        new = lines - before
        assert not new or set(new.values()) == {1}, f"logged more than once: {new}"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
