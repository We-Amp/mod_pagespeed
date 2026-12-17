#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the nginx provider's reload wait diagnostics, without a
server: the message a reload wait that ran out raises, and the host load
snapshot it carries.

Run with: python -m pytest -v test_daemon_html_provider_nginx.py
"""

import os
import tempfile

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework import daemon_html_provider_nginx as nginx


def test_the_message_keeps_its_leading_text_and_names_what_the_probe_saw():
    msg = nginx.generation_timeout_message(
        "a", 7, 120.04, "6", None, "TimeoutError('timed out')", "/proc/loadavg: 9.1 8.0 7.2")
    assert msg.startswith("nginx a did not serve generation 7 (")
    assert "after 120.0 s" in msg
    assert "last generation seen 6" in msg
    assert "accepting workers not counted" in msg
    assert "last probe error TimeoutError('timed out')" in msg
    assert msg.endswith("; host load: /proc/loadavg: 9.1 8.0 7.2")


def test_the_message_counts_the_accepting_workers_of_the_new_generation():
    msg = nginx.generation_timeout_message("b", 3, 2.5, "3", 2, None, "")
    assert msg == ("nginx b did not serve generation 3 (after 2.5 s: last generation "
                   "seen 3, 2 accepting worker(s), no probe error)")


def test_the_message_says_when_no_probe_answered():
    msg = nginx.generation_timeout_message("a", 1, 1.0, None, None, "ConnectionRefusedError()", "")
    assert "no probe answered" in msg
    assert "host load" not in msg


def test_the_message_names_an_answer_without_a_generation_header():
    assert "last generation seen (none)" in nginx.generation_timeout_message(
        "a", 1, 1.0, "", None, None, "")


def test_the_host_load_snapshot_reads_the_files_that_exist():
    with tempfile.TemporaryDirectory() as d:
        loadavg = os.path.join(d, "loadavg")
        cpu = os.path.join(d, "cpu")
        with open(loadavg, "w") as f:
            f.write("12.5 9.0 4.1 3/900 4242\n")
        with open(cpu, "w") as f:
            f.write("some avg10=80.00 avg60=40.00 avg300=10.00 total=1\n"
                    "full avg10=0.00 avg60=0.00 avg300=0.00 total=0\n")
        snap = conf.host_load_snapshot((loadavg, os.path.join(d, "missing"), cpu))
    assert snap == (f"{loadavg}: 12.5 9.0 4.1 3/900 4242; "
                    f"{cpu}: some avg10=80.00 avg60=40.00 avg300=10.00 total=1 | "
                    "full avg10=0.00 avg60=0.00 avg300=0.00 total=0")


def test_the_host_load_snapshot_never_raises():
    with tempfile.TemporaryDirectory() as d:
        undecodable = os.path.join(d, "bad")
        with open(undecodable, "wb") as f:
            f.write(b"\xff\xfe\xfa")
        # A directory, a missing file and bytes that are not text: all skipped.
        assert conf.host_load_snapshot((d, os.path.join(d, "missing"), undecodable)) == ""
    # The default files: whatever this host has, it is a string.
    assert isinstance(conf.host_load_snapshot(), str)
