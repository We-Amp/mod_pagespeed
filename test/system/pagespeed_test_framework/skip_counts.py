# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Fails a full system-test run that skips more cases than it is known to.

A pytest plugin: with `-p pagespeed_test_framework.skip_counts` and
PAGESPEED_SKIP_COUNTS=<file>, the run fails when a case is skipped for a reason
the file does not list, or when a reason skips clearly more cases than listed.
Fewer skipped cases never fail it.  The file has one line per reason, the
number of cases and the reason; `#` starts a comment line.  The run prints its
own lines when it fails, to copy after a deliberate change.
"""

import collections
import os
import re
from typing import Dict, List

import pytest

# A reason may skip this many more cases than listed: a few new cases for
# another server need no change here, a lane that is switched off does.
_SLACK = 10

_counts: Dict[str, int] = collections.Counter()
_errors: List[str] = []


def normalize(reason: str) -> str:
    """The reason on one line, without the parts that differ between runs."""
    reason = re.sub(r"\s+", " ", reason).strip()
    if reason.startswith("Skipped: "):
        reason = reason[len("Skipped: "):]
    return re.sub(r"\d+", "N", reason)


def parse(text: str) -> Dict[str, int]:
    listed = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            count, reason = line.split(None, 1)
            listed[reason.strip()] = int(count)
    return listed


def compare(counts: Dict[str, int], listed: Dict[str, int]) -> List[str]:
    errors = []
    for reason, count in sorted(counts.items()):
        if reason not in listed:
            errors.append(f"{count} cases skipped for a new reason: {reason}")
        elif count > listed[reason] + _SLACK:
            errors.append(f"{count} cases skipped, {listed[reason]} listed: {reason}")
    return errors


def pytest_runtest_logreport(report):
    if report.skipped and not hasattr(report, "wasxfail"):
        longrepr = report.longrepr
        reason = longrepr[2] if isinstance(longrepr, tuple) else str(longrepr)
        _counts[normalize(reason)] += 1


@pytest.hookimpl(tryfirst=True)
def pytest_sessionfinish(session):
    with open(os.environ["PAGESPEED_SKIP_COUNTS"], encoding="utf-8") as f:
        _errors.extend(compare(_counts, parse(f.read())))
    if _errors and session.exitstatus == pytest.ExitCode.OK:
        session.exitstatus = pytest.ExitCode.TESTS_FAILED


def pytest_terminal_summary(terminalreporter):
    if not _errors:
        return
    for error in _errors:
        terminalreporter.write_line(f"skipped cases: {error}", red=True)
    terminalreporter.write_line(
        f"This run's counts, for {os.environ['PAGESPEED_SKIP_COUNTS']}:")
    for reason, count in sorted(_counts.items()):
        terminalreporter.write_line(f"{count} {reason}")
