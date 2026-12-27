#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the Apache provider's settle(), without a server.

settle() must not return while a request the provider has an answer for has
no access log line yet: httpd writes that line after the request's HTML
cache commit, so returning earlier would let a row read the volume before
the commit.

The reload's generation probes are waited for the same way, but only the
ones the new generation answered: a child of the previous generation may
still take a probe right after the signal and log it elsewhere.

The probes' budget starts once the server parent logs its "... resuming
normal operations" line for this reload (AH00163 under prefork: it has
reread the configuration); the configuration load has a cap of its own.

Run with: python -m pytest -v test_daemon_html_provider_apache.py
"""

import http.client
import json
import os
import tempfile
import threading
import time

import pytest

from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework import daemon_html_provider_apache as apache
from pagespeed_test_framework.daemon_html_provider_apache import ApacheProvider


def _provider(log_path: str) -> ApacheProvider:
    p = ApacheProvider.__new__(ApacheProvider)
    p.access_log = log_path
    p.answered = {}
    p.answered_what = {}
    p.answered_lock = threading.Lock()
    p.log_offset = 0
    p.settle_timeout_s = 0.3
    return p


@pytest.fixture
def log_path():
    fd, path = tempfile.mkstemp()
    os.close(fd)
    yield path
    os.unlink(path)


def test_an_answered_request_without_a_line_holds_settle(log_path):
    p = _provider(log_path)
    p.answered = {40001: 1}
    with pytest.raises(AssertionError, match="never finished"):
        p.settle()


def test_settle_returns_once_the_line_is_there(log_path):
    p = _provider(log_path)
    p.answered = {40001: 1}
    p.settle_timeout_s = 5

    def write_later():
        time.sleep(0.2)
        with open(log_path, "a") as f:
            f.write("40001 200 GET /page\n")

    t = threading.Thread(target=write_later)
    t.start()
    start = time.monotonic()
    p.settle()
    t.join()
    assert time.monotonic() - start >= 0.15


def test_a_second_request_on_the_same_port_needs_its_own_line(log_path):
    p = _provider(log_path)
    with open(log_path, "a") as f:
        f.write("40001 200 GET /page\n")
    p.answered = {40001: 2}
    with pytest.raises(AssertionError):
        p.settle()


def test_lines_before_the_window_do_not_count(log_path):
    with open(log_path, "a") as f:
        f.write("40001 410 GET /__dhc_generation_1\n")
    p = _provider(log_path)
    p.log_offset = os.path.getsize(log_path)
    p.answered = {40001: 1}
    with pytest.raises(AssertionError):
        p.settle()


class _FakeServer:
    """Answers each probe with the next (status, line) of a script: line is
    the access log line the answer writes to the row's log (None: written
    in another vhost's log, or not yet), with {port} for the client port."""

    def __init__(self, log_path, script):
        self.log_path = log_path
        self.script = list(script)
        self.port = 50000
        # With an error log: how many probes came before its "resuming normal
        # operations" line (AH00163 under prefork).
        # Until that line only the previous generation runs, and it answers
        # 404 (its configuration has no probe path for this generation).
        self.error_log = None
        self.before_resume = 0

    def connect(self, host):
        self.port += 1
        server, port = self, self.port

        class Sock:
            def getsockname(self):
                return ("127.0.0.1", port)

        class Answer:
            def __init__(self, status):
                self.status = status

            def read(self):
                return b""

            def getheaders(self):
                return []

        class Conn:
            sock = Sock()

            def putrequest(self, method, path, **kw):
                self.path = path

            def putheader(self, name, value):
                pass

            def endheaders(self):
                pass

            def getresponse(self):
                if server.error_log is not None:
                    with open(server.error_log) as f:
                        if "resuming normal operations" not in f.read():
                            server.before_resume += 1
                            return Answer(404)
                status, line = server.script.pop(0)
                if line is not None:
                    with open(server.log_path, "a") as f:
                        f.write(line.format(port=port, path=self.path) + "\n")
                return Answer(status)

            def close(self):
                pass

        return Conn()


RESUMED = ("[Thu Dec 10 05:00:00.000000 2026] [mpm_prefork:notice] [pid 4242] "
           "AH00163: Apache/2.4 configured -- resuming normal operations\n")
RESTARTING = ("[Thu Dec 10 05:00:00.000000 2026] [mpm_prefork:notice] [pid 4242] "
              "AH00171: Graceful restart requested, doing restart\n")


class _Clock:
    """The provider's clock: real time plus whatever a fake configuration
    load claims to have taken. Everything else is the time module's."""

    def __init__(self):
        self.skew = 0.0

    def monotonic(self):
        return time.monotonic() + self.skew

    def __getattr__(self, name):
        return getattr(time, name)


PARENT = ("4242", "777")


class _FakeParent:
    """Stands in for sudo and /proc. stat and tail read the fake error log
    (or fail, when told to); SIGUSR1 makes the parent write `writes` to the
    error log after load_s (nothing, when None), with the provider's clock
    moved on by load_skew_s more; after exit_s the parent is gone."""

    def __init__(self, error_log, clock, load_s=0.0, load_skew_s=0.0):
        self.error_log = error_log
        self.clock = clock
        self.load_s = load_s
        self.load_skew_s = load_skew_s
        self.writes = RESUMED
        self.truncate = False
        self.exit_s = None
        self.exited = threading.Event()
        self.fail = set()
        self.loaders = []

    def server_parent(self, pid):
        return "an exited process" if self.exited.is_set() else PARENT

    def run(self, argv, **kw):
        ok = apache.subprocess.CompletedProcess
        text = kw.get("text", False)
        if argv[:2] == ["sudo", "stat"] and "stat" in self.fail:
            return ok(argv, 1, "", "stat: cannot statx: Permission denied\n")
        if argv[:2] == ["sudo", "tail"] and "tail" in self.fail:
            return ok(argv, 1, b"", b"tail: cannot open: Permission denied\n")
        if argv[:3] == ["sudo", "stat", "-c"]:
            return ok(argv, 0, f"{os.path.getsize(argv[-1])}\n", "")
        if argv[:3] == ["sudo", "tail", "-c"]:
            with open(argv[-1], "rb") as f:
                f.seek(int(argv[3].lstrip("+")) - 1)
                data = f.read()
            return ok(argv, 0, data.decode("latin-1") if text else data, "" if text else b"")
        if argv[:3] == ["sudo", "kill", "-USR1"]:
            def load():
                if self.exit_s is not None:
                    time.sleep(self.exit_s)
                    self.exited.set()
                if self.load_s is None:
                    return
                time.sleep(self.load_s)
                self.clock.skew += self.load_skew_s
                with open(self.error_log, "w" if self.truncate else "a") as f:
                    f.write(self.writes)
            t = threading.Thread(target=load)
            t.start()
            self.loaders.append(t)
        return ok(argv, 0, "", "")


FAKE_PARENTS = []


@pytest.fixture(autouse=True)
def _join_fake_parents():
    yield
    while FAKE_PARENTS:
        for t in FAKE_PARENTS.pop().loaders:
            t.join()


@pytest.fixture
def error_log():
    fd, path = tempfile.mkstemp()
    os.close(fd)
    yield path
    os.unlink(path)


def _reloading_provider(log_path, script, monkeypatch, error_log, vhost=None,
                        load_s=0.0, load_skew_s=0.0):
    p = _provider(log_path)
    p.generation = 7
    p.live = {"vhost": vhost or {}}
    p.tested_shapes = {"shape"}
    p.process_ports = {}
    server = _FakeServer(log_path, script)
    server.error_log = error_log
    p.fake_server = server
    p._connect = server.connect
    p._parent_pid = lambda: 4242
    p.error_log = error_log
    clock = _Clock()
    monkeypatch.setattr(apache, "time", clock)
    p.fake_parent = _FakeParent(error_log, clock, load_s, load_skew_s)
    FAKE_PARENTS.append(p.fake_parent)
    p.parent_identity = PARENT
    monkeypatch.setattr(apache, "_server_parent", p.fake_parent.server_parent)
    monkeypatch.setattr(apache.subprocess, "run", p.fake_parent.run)
    return p


NEW = (410, "{port} 410 GET {path} 9001")


def test_a_probe_the_previous_generation_answered_elsewhere_is_not_waited_for(
        log_path, error_log, monkeypatch):
    # Right after the signal a child of the previous generation takes the
    # first probe; the row's host moved to another listener with this
    # reload, so the old configuration answers it in another vhost (404)
    # and logs it there. The new generation answers the next five.
    p = _reloading_provider(log_path, [(404, None)] + [NEW] * 5, monkeypatch, error_log)
    p._graceful("shape")
    p.settle()
    assert sum(p.answered.values()) == 5


def test_an_unfinished_new_generation_probe_still_holds_settle(log_path, error_log,
                                                               monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 4 + [(410, None)], monkeypatch, error_log)
    p._graceful("shape")
    with pytest.raises(AssertionError, match=r"never finished.*410 GET /__dhc_generation_7"):
        p.settle()


def test_a_stray_previous_generation_line_does_not_end_a_portless_settle(
        log_path, error_log, monkeypatch):
    # htaccess-keyed-address: settle() compares totals only. The previous
    # generation's answer is logged in the row's own log (same vhost), the
    # new generation's last probe is not there yet: settle() must wait.
    p = _reloading_provider(
        log_path, [(404, "0 404 GET {path} 8001")] + [NEW] * 4 + [(410, None)],
        monkeypatch, error_log, vhost={"front_controller": "htaccess-keyed-address"})
    p._graceful("shape")
    with pytest.raises(AssertionError, match="never finished"):
        p.settle()


def test_the_probes_start_once_the_parent_logs_ah00163(log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log,
                            load_s=0.3)
    p._graceful("shape")
    assert p.fake_server.before_resume == 0
    assert sum(p.answered.values()) == 5


def test_a_configuration_load_past_the_cap_fails_with_its_own_message(
        log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=0.0)
    p.fake_parent.writes = RESTARTING
    p.config_load_cap_s = 0.3
    with pytest.raises(AssertionError,
                       match=r"server parent did not finish loading the configuration "
                             r"within 0\.3 s; error log since the reload:\n.*AH00171"):
        p._graceful("shape")
    # No probe was sent: the slow step is named, not the probes.
    assert p.answered == {}


def test_the_probe_budget_starts_at_ah00163_not_at_the_signal(
        log_path, error_log, monkeypatch):
    # The configuration load takes 31 s, longer than the whole (here 30 s)
    # probe budget; the new generation then answers at once. Counted from
    # the signal the budget would be spent before the first probe.
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log,
                            load_s=0.1, load_skew_s=31)
    p.probe_budget_s = 30.0
    p._graceful("shape")
    assert sum(p.answered.values()) == 5


def _scripted_probes(p, script):
    """Probes answered with the next entry of script (a status, or an
    exception to raise), the last one repeating."""
    script = list(script)

    def send(method, path, host, headers, process=None, count=True):
        step = script.pop(0) if len(script) > 1 else script[0]
        if isinstance(step, Exception):
            raise step
        return conf.Response(step, [], b"")
    p._send = send


def test_a_probe_error_after_an_answer_is_the_one_reported(log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [], monkeypatch, error_log, load_s=0.1)
    p.probe_budget_s = 0.3
    _scripted_probes(p, [404, OSError("refused")])
    with pytest.raises(AssertionError) as e:
        p._graceful("shape")
    msg = str(e.value)
    assert msg.startswith("the server never answered with the row's configuration "
                          "(generation 7, after ")
    assert "last probe failed: OSError('refused'))" in msg
    # Not a bare 404: the host load in the message has numbers of its own.
    assert "last probe status" not in msg


def test_an_answer_after_a_probe_error_drops_the_error(log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [], monkeypatch, error_log, load_s=0.1)
    p.probe_budget_s = 0.3
    _scripted_probes(p, [OSError("refused"), 404])
    with pytest.raises(AssertionError) as e:
        p._graceful("shape")
    msg = str(e.value)
    assert ": last probe status 404)" in msg
    assert "refused" not in msg


def test_an_ah00163_line_before_the_signal_is_ignored(log_path, error_log, monkeypatch):
    # The previous reload's AH00163 is already in the log: the wait must
    # not take it for this reload's.
    with open(error_log, "a") as f:
        f.write(RESUMED)
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log,
                            load_s=None)
    p.config_load_cap_s = 0.3
    with pytest.raises(AssertionError, match="did not finish loading the configuration"):
        p._graceful("shape")


def test_the_event_mpm_line_ends_the_wait_too(log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=0.1)
    p.fake_parent.writes = RESUMED.replace("mpm_prefork", "mpm_event").replace(
        "AH00163", "AH00489")
    p._graceful("shape")
    assert sum(p.answered.values()) == 5


def test_a_parent_that_exits_while_loading_fails_at_once(log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=None)
    p.fake_parent.exit_s = 0.2
    with open(error_log, "a") as f:
        f.write(RESTARTING)
    start = time.monotonic()
    with pytest.raises(AssertionError,
                       match=r"server parent exited while loading the configuration "
                             r"\(an exited process\)"):
        p._graceful("shape")
    assert time.monotonic() - start < 5
    assert p.answered == {}


def test_a_configuration_failed_line_fails_at_once(log_path, error_log, monkeypatch):
    # The parent logs AH00020 and exits; the line is enough, even while
    # /proc still shows the process.
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=0.2)
    p.fake_parent.writes = (RESTARTING +
                            "AH00526: Syntax error on line 3 of /etc/apache2/sites-enabled/x\n"
                            "AH00020: Configuration Failed, exiting\n")
    start = time.monotonic()
    with pytest.raises(AssertionError,
                       match=r"(?s)exited while loading the configuration \(logged that the "
                             r"configuration failed\).*AH00526: Syntax error"):
        p._graceful("shape")
    assert time.monotonic() - start < 5


def test_an_error_log_that_cannot_be_read_fails_with_the_step(log_path, error_log,
                                                              monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=None)
    p.fake_parent.fail.add("tail")
    with pytest.raises(AssertionError) as e:
        p._graceful("shape")
    assert str(e.value).startswith(f"reading the error log {error_log} while waiting "
                                   "for the reload failed: tail: cannot open")
    assert "b'" not in str(e.value)


def test_an_error_log_size_that_cannot_be_read_fails_before_the_signal(
        log_path, error_log, monkeypatch):
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log)
    p.fake_parent.fail.add("stat")
    with pytest.raises(AssertionError, match="cannot read its size before the reload"):
        p._graceful("shape")
    assert p.fake_parent.loaders == []  # never signalled


def test_an_error_log_that_shrinks_is_read_from_its_start(log_path, error_log, monkeypatch):
    # Rotated or truncated after the offset was taken: the new, shorter log
    # holds this reload's line.
    with open(error_log, "a") as f:
        f.write(RESTARTING * 20)
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=0.1)
    p.fake_parent.truncate = True
    p.config_load_cap_s = 2
    p._graceful("shape")
    assert sum(p.answered.values()) == 5


def test_a_failure_code_inside_another_message_does_not_fail_the_reload(
        log_path, error_log, monkeypatch):
    # Only a line whose message starts with the code is the parent's own.
    p = _reloading_provider(log_path, [NEW] * 5, monkeypatch, error_log, load_s=0.1)
    # Old children log these while the parent loads; its resume line follows.
    noise = ("[Thu Dec 10 05:00:00.000000 2026] [pagespeed:warn] [pid 951] "
             "Fetch timed out: http://127.0.0.1:8090/AH00020: x\n"
             "[Thu Dec 10 05:00:00.000000 2026] [core:error] [pid 952] "
             "[client 127.0.0.1:5000] AH00126: Invalid URI \"/AH00016: x\"\n")
    p.fake_parent.writes = noise

    def then_resume():
        time.sleep(0.8)
        with open(error_log, "a") as f:
            f.write(RESUMED)
    t = threading.Thread(target=then_resume)
    t.start()
    p.fake_parent.loaders.append(t)
    p._graceful("shape")
    assert sum(p.answered.values()) == 5
    # The same codes as the message's own start do fail it, with or
    # without the fields in front.
    assert apache.CONFIG_FAILED_LINE.match("AH00016: Configuration Failed")
    assert apache.CONFIG_FAILED_LINE.match(
        "[Thu Dec 10 05:00:00.0 2026] [core:emerg] [pid 1] AH00020: Configuration Failed, exiting")


def test_the_error_log_is_read_from_exactly_the_offset(log_path, error_log, monkeypatch):
    head = "no bracket on this line\n[x] AH00163: half"
    tail = " a line\nAH00020: next\n"
    with open(error_log, "w") as f:
        f.write(head + tail)
    p = _reloading_provider(log_path, [], monkeypatch, error_log)
    assert p._error_log_since(len(head)) == tail
    assert p._error_log_since(0) == head + tail



# rearm_breaker: the trip is re-armed only once the record holds it, and the
# answer must say it re-armed (a refused or failed re-arm answers 200 too).

def _status(state, record_state="armed", generation="0", trip_time_s=0,
            pending=None, unreadable=False):
    s = {"available": True, "persisted": True, "state": state,
         "mode": "report-only", "unreadable": unreadable,
         "record": {"generation": generation, "state": record_state,
                    "counter": "none" if record_state == "armed" else
                    "daemon_html_hit_forbidden_header",
                    "trip_time_s": trip_time_s},
         "write_pending": pending is not None}
    if pending is not None:
        s["pending"] = pending
    return s


def _rearm_provider(statuses, answers):
    """A provider whose breaker GETs answer `statuses` in turn (the last one
    repeats) and whose re-arm POSTs answer `answers` in turn."""
    p = ApacheProvider.__new__(ApacheProvider)
    p.posted = []
    seen = iter(statuses)
    last = [None]

    def breaker():
        last[0] = next(seen, last[0])
        return last[0]

    def send(method, path, host, headers, process=None, count=True):
        assert method == "POST"
        p.posted.append(path)
        status, body = answers[len(p.posted) - 1]
        return conf.Response(status, [], json.dumps(body).encode())

    p._breaker = breaker
    p._send = send
    return p


REARMED = {"success": True, "outcome": "rearmed", "message": "re-armed"}
PENDING = {"generation": "0", "state": "content",
           "counter": "daemon_html_hit_forbidden_header", "trip_time_s": 1765000000}


def test_rearm_waits_for_a_trip_that_is_not_written_yet(monkeypatch):
    # The process that tripped runs tripped at once, but its record is still
    # the armed one until its write lands: re-arming that names 0:0 and
    # re-arms nothing.
    monkeypatch.setattr(apache.time, "sleep", lambda s: None)
    p = _rearm_provider(
        [_status("content", pending=PENDING),
         _status("content", pending=PENDING),
         _status("content", "content", "0", 1765000000)],
        [(200, REARMED)])
    p.rearm_breaker()
    assert p.posted == ["/pagespeed_admin/html_cache_breaker?rearm=0:1765000000"]


def test_rearm_names_the_record_of_another_process(monkeypatch):
    monkeypatch.setattr(apache.time, "sleep", lambda s: None)
    p = _rearm_provider([_status("hit-path", "hit-path", "3", 1765000123)],
                        [(200, REARMED)])
    p.rearm_breaker()
    assert p.posted == ["/pagespeed_admin/html_cache_breaker?rearm=3:1765000123"]


def test_rearm_clears_an_unreadable_record_by_naming_zero(monkeypatch):
    monkeypatch.setattr(apache.time, "sleep", lambda s: None)
    p = _rearm_provider([_status("content", unreadable=True)], [(200, REARMED)])
    p.rearm_breaker()
    assert p.posted == ["/pagespeed_admin/html_cache_breaker?rearm=0:0"]


@pytest.mark.parametrize("answer", [
    {"success": False, "outcome": "refused", "message": "refused: ..."},
    {"success": False, "outcome": "failed", "message": "failed: ... try again"},
    {"success": True, "outcome": "not_tripped", "message": "nothing to re-arm"},
])
def test_a_rearm_that_did_not_rearm_fails_the_row(monkeypatch, answer):
    monkeypatch.setattr(apache.time, "sleep", lambda s: None)
    p = _rearm_provider([_status("content", "content", "0", 1765000000)],
                        [(200, answer)])
    with pytest.raises(AssertionError, match=answer["outcome"]):
        p.rearm_breaker()


def test_a_trip_that_never_reaches_the_record_fails_the_row(monkeypatch):
    clock = [0.0]
    monkeypatch.setattr(apache.time, "monotonic", lambda: clock[0])

    def sleep(s):
        clock[0] += s
    monkeypatch.setattr(apache.time, "sleep", sleep)
    p = _rearm_provider([_status("content", pending=PENDING)], [])
    with pytest.raises(AssertionError, match="never showed a trip"):
        p.rearm_breaker()
    assert p.posted == []


def test_the_rearm_target_follows_the_console_rule():
    assert conf.breaker_rearm_target({"available": False}) is None
    assert conf.breaker_rearm_target(_status("armed")) is None
    assert conf.breaker_rearm_target(_status("content", pending=PENDING)) is None
    assert conf.breaker_rearm_target(_status("content", unreadable=True)) == "0:0"
    assert conf.breaker_rearm_target(
        _status("content", "content", "18446744073709551614", 7)) == "18446744073709551614:7"
    assert conf.rearm_answer_failure("0:7", 200, json.dumps(REARMED).encode()) is None
    assert "answered 200" in conf.rearm_answer_failure("0:7", 200, b"not json")
    assert "answered 403" in conf.rearm_answer_failure("0:7", 403, json.dumps(REARMED).encode())


def test_a_closed_provider_leaves_its_origin_port_to_the_next():
    first = ApacheProvider.__new__(ApacheProvider)
    first.app = None
    first.origin = apache._Origin(0)
    first.origin.configure(200, [], b"first", False)
    port = first.origin.server.server_port
    kept = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    second = None
    try:
        kept.request("GET", "/")
        assert kept.getresponse().read() == b"first"
        first.close()
        second = apache._Origin(port)
        second.configure(200, [], b"second", False)
        # The first origin does not answer on a connection kept alive either.
        with pytest.raises((http.client.HTTPException, OSError)):
            kept.request("GET", "/")
            kept.getresponse()
        kept.close()
        kept.request("GET", "/")
        assert kept.getresponse().read() == b"second"
    finally:
        kept.close()
        first.close()
        if second is not None:
            second.close()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
