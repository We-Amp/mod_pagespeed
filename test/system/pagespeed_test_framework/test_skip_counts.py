#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""A run with the skip_counts plugin fails on skips its list does not have."""

import os
import pathlib
import subprocess
import sys

import pytest

from pagespeed_test_framework.pytest_main import run_pytest

_FRAMEWORK_PARENT = str(pathlib.Path(__file__).absolute().parent.parent)

_CASES = """
import pytest

@pytest.mark.parametrize("i", range(20))
def test_skips(i):
    pytest.skip("requires the lane on port 8080")

@pytest.mark.xfail(reason="known")
def test_expected_failure():
    assert False

def test_passes():
    pass
"""


@pytest.mark.parametrize("listed, exit_code, output", [
    ("# a comment\n20 requires the lane on port N\n", 0, ""),
    ("10 requires the lane on port N\n", 0, ""),
    ("300 requires the lane on port N\n5 not seen in this run\n", 0, ""),
    ("9 requires the lane on port N\n", 1, "20 cases skipped, 9 listed: requires the lane on port N"),
    ("20 something else\n", 1, "20 cases skipped for a new reason: requires the lane on port N"),
])
def test_skip_counts(tmp_path, listed, exit_code, output):
    (tmp_path / "test_cases.py").write_text(_CASES)
    (tmp_path / "counts.txt").write_text(listed)
    env = dict(os.environ, PAGESPEED_SKIP_COUNTS=str(tmp_path / "counts.txt"))
    env["PYTHONPATH"] = os.pathsep.join(
        [_FRAMEWORK_PARENT] + [p for p in sys.path if p])
    result = subprocess.run(
        [sys.executable, "-m", "pytest", "-p", "no:cacheprovider",
         "-p", "pagespeed_test_framework.skip_counts", "test_cases.py"],
        cwd=tmp_path, env=env, capture_output=True, text=True, timeout=60)
    assert result.returncode == exit_code, result.stdout + result.stderr
    assert output in result.stdout


if __name__ == "__main__":
    run_pytest([__file__, "-v"])
