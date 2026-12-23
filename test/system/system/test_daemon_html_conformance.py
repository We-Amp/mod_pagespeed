#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""HTML cache conformance: every `live` row of
test/system/daemon_html/conformance_cases.json against this lane's server.

The runner core (pagespeed_test_framework.daemon_html_conformance) drives the
rows; a per-lane provider drives the server. A lane whose port is in
daemon_html_conformance.PROVIDER_PORTS must ship the module
`pagespeed_test_framework.daemon_html_provider_<port>` exposing
`make_provider(server_config) -> Provider`; a missing one fails the lane.
A lane outside that set skips every row until its provider lands.

The mode audit (test_live_row_mode_audit) runs every serve-variants row that
asks for a Markdown copy again in serve-cached-html, which must answer it the
same way (daemon_html_conformance.mode_audit_rows).

Skips (enforced by test/system/conftest.py once the lane provides the
daemon_html_conformance fixture): the Apache lane collects only the rows
whose `ports` include it (the others are reported deselected) and fails the
run on any skip; another lane may skip only a row whose `ports` leave it
out.
"""

import glob
import os
import subprocess

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework.client import _read_fetch_until_retries, _read_timeout_multiplier

CASES = conf.load_cases()
# The rows this lane runs: a row pending on its port is not collected.
LANE_PORT = conf.lane_port(os.environ.get("PAGESPEED_SERVER_TYPE", "auto"))
ROWS = conf.live_rows(CASES, LANE_PORT)
# A row's own ceiling: its reload waits (up to 120 s each, sized to ride out
# a stall of the whole host) and its settle (up to 90 s) must report their
# own errors before pytest-timeout's 120 s default stops the row. Never below
# the ceiling conftest scales for a slow lane.
ROW_TIMEOUT_S = max(300, int(120 * _read_timeout_multiplier() * (1 + _read_fetch_until_retries())))


def _port(server_config):
    return conf.lane_port(server_config.server_type)


# What each port's provider needs from its lane, as a lane fixture: without
# it (a lane that runs no optimizer worker) the rows have nothing to run on.
PROVIDER_FIXTURES = {
    "apache": "daemon_html_conformance",
    "nginx": "daemon_html_conformance",
    # The IIS provider runs inside the IIS rig's guest
    # (test/system/iis/html_conformance/); the IIS system-test lane does not
    # advertise the fixture, so it skips these rows.
    "iis": "daemon_html_conformance",
}


# The circuit breaker must stay armed through the whole live matrix: no row's
# request input may reach a counter that correct code never moves. Read
# around every row (the counters are summed over the server's processes), so
# a trip names its row, and a trip record left behind cannot skew the rows
# after it unnoticed. A row that trips the breaker on purpose (a
# live-m2-breaker-trip-* row, through the test equipment) names each breaker
# counter it moves in a counter_delta, which the row itself asserts, and
# re-arms before it ends: its record is read like every other row's.
BREAKER_COUNTERS = (
    "daemon_html_breaker_tripped_hit_path",
    "daemon_html_breaker_tripped_content",
    "daemon_html_breaker_file_unreadable",
    "daemon_html_trip_write_failed",
)


def _volume_path(provider):
    path = getattr(provider, "volume_path", None)
    if isinstance(path, str):
        return path
    path = getattr(provider, "volume", None)
    return path if isinstance(path, str) else None


def _read_record(path):
    """The record's bytes. The server's user owns it (mode 0660), so a lane
    whose test user is another reads it through sudo."""
    try:
        with open(path, "rb") as f:
            return f.read(128)
    except PermissionError:
        out = subprocess.run(["sudo", "-n", "cat", path], capture_output=True)
        if out.returncode != 0:
            raise
        return out.stdout[:128]


def allowed_breaker_moves(row):
    """The breaker counters the row's own counter_delta expectations name."""
    names = set()
    for step in row.get("live", {}).get("steps", []):
        names |= set(step.get("expect", {}).get("counter_delta", {})) & set(BREAKER_COUNTERS)
    return names


def breaker_failures(provider, before=None, allowed=frozenset()):
    counters = provider.counters()
    before = before or {}
    # Summed over the server's live processes: a process that ends takes its
    # counts with it, so only a rise is a trip.
    failures = [f"{name} moved by {counters.get(name, 0) - before.get(name, 0)} "
                "(the circuit breaker must stay armed)"
                for name in BREAKER_COUNTERS
                if name not in allowed and counters.get(name, 0) > before.get(name, 0)]
    # A process that only adopts a trip counts nothing, so the record beside
    # the volume is read too: none, or an armed one ("pshb1 <generation> 0 ...").
    volume = _volume_path(provider)
    if volume is not None:
        for record in glob.glob(glob.escape(volume) + ".html-trip.*"):
            try:
                data = _read_record(record)
            except OSError as e:
                failures.append(f"{record}: unreadable ({e}); the breaker runs tripped")
                continue
            fields = data[:128].decode("ascii", "replace").split(" ")
            if len(fields) < 3 or fields[0] != "pshb1" or fields[2] != "0":
                failures.append(f"{record}: {' '.join(fields[:4])!r} (the circuit breaker tripped)")
    return failures


@pytest.fixture(scope="module")
def provider(server_config):
    port = _port(server_config)
    needed = PROVIDER_FIXTURES.get(port)
    provided = {n.strip() for n in os.environ.get("PAGESPEED_LANE_FIXTURES", "").split(",")}
    if needed is not None and needed not in provided:
        pytest.skip(f"lane fixture {needed} not provided")
    p = conf.load_provider(port, server_config) if port is not None else None
    if p is None:
        pytest.skip(f"no HTML cache conformance provider for the {server_config.server_type} lane yet")
    yield p
    p.close()


@pytest.mark.timeout(ROW_TIMEOUT_S)
@pytest.mark.parametrize("row", ROWS, ids=[r["id"] for r in ROWS])
def test_live_row(provider, row):
    reason = conf.skip_reason(row, provider.port)
    if reason is not None:
        if provider.port in conf.ZERO_SKIP_PORTS:
            pytest.fail(f"{reason}: the {provider.port} lane runs no row for another port")
        pytest.skip(reason)
    before = provider.counters()
    runner = conf.RowRunner(provider, row, CASES["bodies"])
    failures = runner.run() + breaker_failures(provider, before, allowed_breaker_moves(row))
    # What each window step saw, for the terminal summary (conftest).
    for w in runner.windows:
        conf.WINDOW_LOG.append(dict(w, row=row["id"]))
    assert failures == [], "\n".join(failures)


# The mode audit: the serve-variants Markdown rows again with DaemonHtmlCache
# serve-cached-html. Outside the table's own accounting (conftest counts
# test_live_row only); a row for another port is skipped here as there.
AUDIT_ROWS = conf.mode_audit_rows(ROWS, LANE_PORT)


@pytest.mark.timeout(ROW_TIMEOUT_S)
@pytest.mark.parametrize("row", AUDIT_ROWS, ids=[r["id"] for r in AUDIT_ROWS])
def test_live_row_mode_audit(provider, row):
    reason = conf.skip_reason(row, provider.port)
    if reason is not None:
        pytest.skip(reason)
    before = provider.counters()
    runner = conf.RowRunner(provider, row, CASES["bodies"])
    failures = runner.run() + breaker_failures(provider, before, allowed_breaker_moves(row))
    assert failures == [], "\n".join(failures)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
