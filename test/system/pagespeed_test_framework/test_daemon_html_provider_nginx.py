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
import types

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework import daemon_html_provider_nginx as nginx


def test_the_message_keeps_its_leading_text_and_names_the_failed_probe():
    msg = nginx.generation_timeout_message(
        "a", 7, 120.04, None, None, "TimeoutError('timed out')", "/proc/loadavg: 9.1 8.0 7.2")
    assert msg == ("nginx a did not serve generation 7 (after 120.0 s: last probe failed: "
                   "TimeoutError('timed out')); host load: /proc/loadavg: 9.1 8.0 7.2")


def test_the_message_counts_the_accepting_workers_of_the_new_generation():
    msg = nginx.generation_timeout_message("b", 3, 2.5, "3", 2, None, "")
    assert msg == ("nginx b did not serve generation 3 (after 2.5 s: last probe answered "
                   "generation 3 with 2 accepting worker(s))")


def test_the_message_names_an_older_generation_and_a_missing_header():
    assert "(after 1.0 s: last probe answered generation 6)" in \
        nginx.generation_timeout_message("a", 7, 1.0, "6", None, None, "")
    assert "last probe answered generation (none)" in nginx.generation_timeout_message(
        "a", 1, 1.0, "", None, None, "")


def test_the_message_says_when_no_probe_was_sent():
    msg = nginx.generation_timeout_message("a", 1, 0.0, None, None, None, "")
    assert msg == "nginx a did not serve generation 1 (after 0.0 s: no probe sent)"


class _Answer:
    def __init__(self, gen):
        self.gen = gen

    def read(self):
        return b""

    def getheader(self, name, default=None):
        return self.gen if name == "X-Dhc-Gen" else default


def _waiting_provider(monkeypatch, script, accepting):
    """A provider whose probes answer with the next entry of script (a
    generation string, or an exception to raise), the last one repeating;
    accepting is the worker count _accepting_workers reports."""
    script = list(script)

    class Conn:
        def __init__(self, *a, **kw):
            pass

        def request(self, *a, **kw):
            pass

        def getresponse(self):
            step = script.pop(0) if len(script) > 1 else script[0]
            if isinstance(step, Exception):
                raise step
            return _Answer(step)

        def close(self):
            pass

    monkeypatch.setattr(nginx.http.client, "HTTPConnection", Conn)
    monkeypatch.setattr(nginx, "RELOAD_TIMEOUT_S", 0.3)
    monkeypatch.setattr(nginx.time, "sleep", lambda s: None)
    monkeypatch.setattr(nginx.conf, "host_load_snapshot", lambda: "")
    p = nginx.NginxProvider.__new__(nginx.NginxProvider)
    p._accepting_workers = lambda inst: accepting
    return p, types.SimpleNamespace(name="a", generation=7, ports={"probe": 1})


def test_a_probe_error_after_an_answer_drops_the_answers_worker_count(monkeypatch):
    p, inst = _waiting_provider(monkeypatch, ["7", OSError("refused")], accepting=2)
    with pytest.raises(nginx.conf.ProviderUnsupported) as e:
        p._wait_generation(inst)
    msg = str(e.value)
    assert msg.startswith("nginx a did not serve generation 7 (after ")
    assert "last probe failed: OSError('refused')" in msg
    assert "accepting" not in msg


def test_an_answer_after_a_probe_error_drops_the_error(monkeypatch):
    p, inst = _waiting_provider(monkeypatch, [OSError("refused"), "6"], accepting=2)
    with pytest.raises(nginx.conf.ProviderUnsupported) as e:
        p._wait_generation(inst)
    msg = str(e.value)
    assert msg.endswith(": last probe answered generation 6)")
    assert "refused" not in msg


def test_the_wait_returns_once_the_new_generation_is_the_one_accepting_worker(monkeypatch):
    p, inst = _waiting_provider(monkeypatch, [OSError("refused"), "6", "7"], accepting=1)
    p._wait_generation(inst)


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


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
