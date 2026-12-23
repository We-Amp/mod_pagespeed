#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""An Apache child ends cleanly while its background thread is at work.

A child reads the optimizer's settings file, pagespeed-shared.conf, on a
background thread, every five seconds. The test puts a named pipe in the
place of that file, so that the thread waits in open() for as long as the test
wants, tells Apache to replace its children, and lets the thread go on while
the children end. The children must wait for the thread, not free the memory it
uses: no child may end on a signal. It must not wait for ever either: when the
thread stays held, the children must be gone all the same.

glibc fills freed memory with a pattern (MALLOC_PERTURB_), so that a thread
that uses freed memory fails at once and not by chance.

The test checks its own conditions: a round in which no thread waits on the
pipe, or in which a request does, is a failure of the test and says so.

Apache only, with the optimizer worker (lane fixture daemon_arm). Needs sudo
without a password.

The test changes Apache's configuration and restarts it, so nothing else may
use the server meanwhile. run_system_tests.sh starts the server and then one
pytest process, which runs its tests one after another; the test refuses to
start under pytest-xdist or next to another pytest process. It signals only
the Apache it started itself, after checking the process, not just its number.
"""

import contextlib
import errno
import glob
import http.client
import os
import re
import signal
import subprocess
import time
from typing import Iterator, List, Optional, Set, Tuple

import pytest

if os.name == "nt":
    pytest.skip("for Apache on Linux", allow_module_level=True)

from pagespeed_test_framework.daemon_html_provider_apache import (
    _proc_stat,
    _server_parent,
)

VARIANTS_HOST = "daemon-html-variants.example.com"
PAGE = "/daemon_html/expires.html"
CONF_DROPIN = "/etc/apache2/conf-enabled/zz-pagespeed-child-exit.conf"
SITES = "/etc/apache2/sites-available"
# The background thread reads the settings file only with AgentOptimize on.
MODE_LINE = "ModPagespeedDaemonHtmlCache serve-variants"
MARK = "#@@child-exit@@"
ENVVARS = "/etc/apache2/envvars"
ENV_LINE = "export MALLOC_PERTURB_=165"
SETTINGS_GLOB = "/tmp/apache_pagespeed_test/**/pagespeed-shared.conf"
# The background thread looks at the file every five seconds.
TICK_S = 5.5
# How long the thread is held after the signal: less than the two seconds a
# child waits for its threads, or (None) until the children are gone.
HOLDS_S = (1.0, None)
# The two seconds, the time Apache itself needs, and room for a busy machine.
EXIT_S = 10.0
# What http.client raises when no complete answer comes, a timeout included.
NO_ANSWER = (OSError, http.client.HTTPException)
CRASH = re.compile(r"exit signal (?:Segmentation|Abort|Bus|Illegal)[^\n]*")


def _sudo(*argv: str, check: bool = True) -> str:
    done = subprocess.run(
        ["sudo", "-n", *argv],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    text = done.stdout.decode("utf-8", errors="replace")
    if check and done.returncode != 0:
        pytest.fail(f"sudo {' '.join(argv)} returned {done.returncode}: {text[-500:]}")
    return text


def _ctl() -> str:
    return os.environ.get("PAGESPEED_APACHE_CTL", "apache2ctl")


# The Apache this test started: the parent's pid and its start time.
_started: Optional[Tuple[str, str]] = None


def _parent_from_pid_file() -> Tuple[str, str]:
    """The httpd parent the pid file names; fails when it names anything else."""
    pid = _sudo("cat", "/var/run/apache2/apache2.pid").strip()
    parent = _server_parent(pid) if pid.isdigit() else "not a number"
    if isinstance(parent, str):
        pytest.fail(f"TEST SETUP: the pid file says {pid!r}: {parent}")
    return parent


def _master() -> str:
    """The pid of the Apache this test started, checked to be still that one."""
    parent = _parent_from_pid_file()
    if parent != _started:
        pytest.fail(f"TEST SETUP: Apache is {parent}, this test started {_started}")
    return parent[0]


def _signal_master(number: int) -> None:
    pid = _master()
    # Once more in the shell that sends the signal, so that no time passes.
    script = (
        'stat=$(cat "/proc/$1/stat") && set -- "$1" "$2" "$3" ${stat##*) } '
        '&& [ "${23}" = "$2" ] && kill "-$3" "$1"'
    )
    _sudo("bash", "-c", script, "signal", pid, _started[1], str(number))


def _children() -> Set[int]:
    out = subprocess.run(
        ["ps", "-o", "pid=,stat=", "--ppid", _master()],
        stdout=subprocess.PIPE,
        timeout=15,
    ).stdout.decode()
    rows = [line.split() for line in out.splitlines()]
    return {int(pid) for pid, stat in rows if not stat.startswith("Z")}


def _is_pytest(argv: List[str]) -> bool:
    names = [os.path.basename(arg) for arg in argv[:4]]
    return any(name in ("pytest", "py.test") for name in names)


def _family(pid: str) -> List[str]:
    """`pid` and the processes above it."""
    line = []
    while pid not in ("0", "") and pid not in line:
        line.append(pid)
        stat = _proc_stat(pid)
        pid = stat[1] if stat else ""
    return line


def _refuse_company() -> None:
    """Fails when other tests may use this server at the same time."""
    if os.environ.get("PYTEST_XDIST_WORKER"):
        pytest.fail("this test restarts Apache: run it without pytest-xdist (-n)")
    me = str(os.getpid())
    for path in glob.glob("/proc/[0-9]*/cmdline"):
        pid = path.split("/")[2]
        try:
            with open(path, "rb") as f:
                argv = f.read().decode("utf-8", errors="replace").split("\0")
        except OSError:
            continue
        if _is_pytest(argv) and pid not in _family(me) and me not in _family(pid):
            pytest.fail(f"this test restarts Apache, and pytest also runs as {pid}: {argv}")


def _wait_until_gone(pids: Set[int]) -> Set[int]:
    """Those of `pids` that are still children of Apache after EXIT_S."""
    deadline = time.monotonic() + EXIT_S
    while pids & _children() and time.monotonic() < deadline:
        time.sleep(0.1)
    return pids & _children()


def _log() -> str:
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    return _sudo("cat", path)


def _get(timeout: float = 8.0) -> int:
    port = int(os.environ.get("PAGESPEED_SECONDARY_PORT", "8081"))
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    with contextlib.closing(connection):
        connection.request("GET", PAGE, headers={"Host": VARIANTS_HOST})
        response = connection.getresponse()
        response.read()
        return response.status


def _wait_until_serving() -> None:
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        with contextlib.suppress(*NO_ANSWER):
            if _get() == 200:
                return
        time.sleep(0.25)
    pytest.fail("Apache does not serve the test page")


def _warm() -> None:
    """Several requests for every child: its first one starts the thread."""
    script = (
        "seq 1 160 | xargs -P 16 -I{} curl -s -m 8 -o /dev/null "
        f"-H 'Host: {VARIANTS_HOST}' "
        f"'http://127.0.0.1:{os.environ.get('PAGESPEED_SECONDARY_PORT', '8081')}{PAGE}?{{}}'"
    )
    subprocess.run(["bash", "-c", script], timeout=120, check=False)


def _threads_on_the_pipe(children: Set[int]) -> int:
    """Threads that wait in open() for the other end of a named pipe."""
    script = "for f in " + " ".join(f"/proc/{p}/task/*/wchan" for p in children)
    script += "; do cat $f 2>/dev/null; echo; done"
    out = _sudo("-u", "www-data", "bash", "-c", script, check=False)
    return out.splitlines().count("wait_for_partner")


@contextlib.contextmanager
def _pipes(files: List[str]) -> Iterator[None]:
    """Named pipes in the place of `files`; the readers go on at the end."""
    for path in files:
        _sudo("mv", path, path + ".real")
        _sudo("mkfifo", "-m", "666", path)
    try:
        yield
    finally:
        for path in files:
            _sudo("mv", path, path + ".pipe")
            _sudo("mv", path + ".real", path)
        ends = []
        for path in files:
            try:
                ends.append(os.open(path + ".pipe", os.O_WRONLY | os.O_NONBLOCK))
            except OSError as e:
                if e.errno != errno.ENXIO:  # nobody waits on this one
                    raise
        time.sleep(0.3)
        for end in ends:
            os.close(end)
        for path in files:
            _sudo("rm", "-f", path + ".pipe")


@pytest.fixture
def apache() -> Iterator[None]:
    """Apache with the settings reader on and freed memory overwritten."""
    if subprocess.run(["sudo", "-n", "true"], check=False).returncode != 0:
        pytest.skip("sudo without a password is needed to signal Apache")
    _refuse_company()
    # `stop` signals the number in the pid file: see that it is an Apache.
    _parent_from_pid_file()
    # CoreDumpDirectory lets the children's owner read what a thread waits in.
    sites = _sudo("grep", "-rl", MODE_LINE, SITES).split()
    add = f"s|^ *{MODE_LINE}$|&\\n  {MARK}\\n  ModPagespeedAgentOptimize on|"
    try:
        _sudo("bash", "-c", f"echo 'CoreDumpDirectory /tmp' > {CONF_DROPIN}")
        _sudo("sed", "-i", add, *sites)
        _sudo("bash", "-c", f"echo '{ENV_LINE}' >> {ENVVARS}")
        _restart_from_scratch()
        yield
    finally:
        _sudo("rm", "-f", CONF_DROPIN)
        _sudo("sed", "-i", f"/{MARK}/,+1d", *sites)
        _sudo("sed", "-i", f"/^{ENV_LINE}$/d", ENVVARS)
        _restart_from_scratch()


def _restart_from_scratch() -> None:
    """Stop and start: the environment of a running master does not change."""
    global _started
    _started = None
    _sudo(_ctl(), "stop", check=False)
    deadline = time.monotonic() + 30
    while subprocess.run(["pgrep", "-x", "apache2"], stdout=subprocess.DEVNULL).returncode == 0:
        if time.monotonic() > deadline:
            pytest.fail("TEST SETUP: an Apache still runs 30 s after the stop")
        time.sleep(0.1)
    _sudo(_ctl(), "start")
    _wait_until_serving()
    # None ran before, so this is the one just started.
    _started = _parent_from_pid_file()


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.requires_fixture("daemon_arm", "daemon_html_report")
@pytest.mark.slow
@pytest.mark.timeout(600)
def test_child_ends_cleanly_while_its_thread_reads(apache: None) -> None:
    files = glob.glob(SETTINGS_GLOB, recursive=True)
    assert files, f"TEST SETUP: no file matches {SETTINGS_GLOB}"
    for name, number in (("graceful", signal.SIGUSR1), ("restart", signal.SIGHUP)):
        for hold in HOLDS_S:
            where = f"{name}, thread held {hold or 'throughout'}"
            _wait_until_serving()
            _warm()
            crashes = len(CRASH.findall(_log()))
            with _pipes(files):
                time.sleep(TICK_S)
                # A request posts the tick that is due by now.
                _warm()
                old = _children()
                held = _threads_on_the_pipe(old)
                assert held > 0, f"TEST SETUP: {where}: no thread waits on the pipe"
                try:
                    status = _get(timeout=2.0)
                except NO_ANSWER as e:
                    pytest.fail(f"TEST SETUP: {where}: a request waits on the pipe: {e}")
                assert status == 200, where
                # Not `apache2ctl graceful`: it checks the configuration first,
                # which takes a time of its own.
                _signal_master(int(number))
                if hold is None:
                    left = _wait_until_gone(old)
                else:
                    time.sleep(hold)
            if hold is not None:
                left = _wait_until_gone(old)
            # The master reports how a child ended when it next looks.
            time.sleep(1.5)
            _wait_until_serving()
            new = CRASH.findall(_log())[crashes:]
            assert not new, f"{where}: {len(new)} of {len(old)} children crashed: {new[0]}"
            assert not left, f"{where}: children still there after {EXIT_S} s: {sorted(left)}"


@pytest.mark.apache_only
def test_refuses_a_pid_that_is_not_apache(monkeypatch: pytest.MonkeyPatch) -> None:
    sent = []

    def sudo(*argv: str, check: bool = True) -> str:
        sent.append(argv)
        return str(os.getpid())

    monkeypatch.setitem(globals(), "_sudo", sudo)
    with pytest.raises(pytest.fail.Exception, match="not an httpd process"):
        _signal_master(signal.SIGUSR1)
    assert [argv[0] for argv in sent] == ["cat"]


@pytest.mark.apache_only
def test_refuses_to_run_in_parallel(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv("PYTEST_XDIST_WORKER", "gw0")
    with pytest.raises(pytest.fail.Exception, match="without pytest-xdist"):
        _refuse_company()
