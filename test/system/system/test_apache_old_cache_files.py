#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""Apache: a graceful restart removes cache files of another cache format.

A config test removes nothing. The file is root's, as one from an earlier
start as root can be, and many virtual hosts of this configuration share the
directory. The cache that is in use, and cache.flush, stay.
"""

import os
import re
import subprocess
import time

import pytest

# The FileCachePath of the lane's main server (setup_apache_test.sh).
CACHE = "/var/cache/mod_pagespeed"


def _sudo(*args, timeout=120):
    return subprocess.run(
        ["sudo", "-n", *args], capture_output=True, text=True, timeout=timeout
    )


def _files():
    r = _sudo("ls", CACHE)
    assert r.returncode == 0, r.stderr
    return set(r.stdout.split())


@pytest.mark.apache_only
@pytest.mark.requires_module
def test_graceful_restart_removes_files_of_another_format():
    try:
        have_sudo = _sudo("true").returncode == 0
    except OSError:
        have_sudo = False
    if not have_sudo:
        pytest.skip("passwordless sudo required to drive apachectl graceful")
    ctl = os.environ.get("PAGESPEED_APACHE_CTL", "apache2ctl")

    before = _files()
    in_use = {f for f in before if re.fullmatch(r"cyclone-\d+-[0-9a-f]{16}\.dat", f)}
    assert in_use, f"no cache volume in {CACHE}: {sorted(before)}"
    other = "cyclone-9-0123456789abcdef.dat"
    assert other not in before
    # The start of a volume, with its header, is a cache file all the same.
    r = _sudo(
        "dd", f"if={CACHE}/{min(in_use)}", f"of={CACHE}/{other}", "bs=1024k", "count=1"
    )
    assert r.returncode == 0, r.stderr
    try:
        r = _sudo(ctl, "-t")
        assert r.returncode == 0, r.stderr
        assert other in _files()

        r = _sudo(ctl, "graceful")
        assert r.returncode == 0, r.stderr
        deadline = time.monotonic() + 60
        while other in _files():
            assert time.monotonic() < deadline, f"{other} was not removed"
            time.sleep(0.5)
        after = _files()
        assert in_use <= after
        assert ("cache.flush" in before) == ("cache.flush" in after)
    finally:
        _sudo("rm", "-f", f"{CACHE}/{other}")


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
