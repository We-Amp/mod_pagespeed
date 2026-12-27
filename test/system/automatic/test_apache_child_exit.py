#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""An Apache child ends cleanly while one of its threads is at work.

First case, a background thread. A child reads the optimizer's settings file, pagespeed-shared.conf, on a
background thread, every five seconds. The test puts a named pipe in the
place of that file, so that the thread waits in open() for as long as the test
wants, tells Apache to replace its children, and lets the thread go on while
the children end. The children must wait for the thread, not free the memory it
uses: no child may end on a signal. It must not wait for ever either: when the
thread stays held, the children must be gone all the same.

glibc fills freed memory with a pattern (MALLOC_PERTURB_), so that a thread
that uses freed memory fails at once and not by chance.

Second case, a request. A page refers to stylesheets that a slow origin holds
back, and the request waits for them (X-PSA-Blocking-Rewrite). Apache then gets
the signal that `httpd -k stop` (SIGTERM) or `httpd -k restart` (SIGHUP) sends:
under the prefork MPM a child ends at once, in the middle of its request, while
a thread of the module still writes that page. `httpd -k graceful` (SIGUSR1)
and `httpd -k graceful-stop` (SIGWINCH) let a child finish its request first;
only when GracefulShutdownTimeout runs out does a graceful-stop send SIGTERM.

The tests check their own conditions: a round in which no thread waits on the
pipe, or in which a request does, or in which no request waits for the slow
origin, is a failure of the test and says so.

Apache only; the first case with the optimizer worker (lane fixture
daemon_arm). Needs sudo without a password.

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
import http.server
import os
import pathlib
import re
import signal
import subprocess
import threading
import time
from typing import Any, Iterator, List, Optional, Set, Tuple

import pytest

from pagespeed_test_framework.daemon_html_provider_apache import (
    _proc_stat,
    _server_parent,
)
from pagespeed_test_framework.server_gone import RunningServer

# Windows has no SIGHUP. This file is still imported there, and its cases are
# skipped one by one (apache_only): a skip of the whole file would count in a
# run that selects other tests.
SIGHUP = getattr(signal, "SIGHUP", 1)

VARIANTS_HOST = "daemon-html-variants.example.com"
PAGE = "/daemon_html/expires.html"
CONF_DROPIN = "/etc/apache2/conf-enabled/zz-pagespeed-child-exit.conf"
SITES = "/etc/apache2/sites-available"
# The background thread reads the settings file only with AgentOptimize on.
MODE_LINE = "ModPagespeedDaemonHtmlCache serve-variants"
MARK = "#@@child-exit@@"
# All children start with the server, and none later: one that starts while the
# settings file is a pipe would read it before it serves anything. After a
# graceful restart Apache may start fewer than StartServers: it does not
# replace a child that ends in the second after it. MinSpareServers brings the
# rest.
POOL = 16
FIXED_POOL = f"""CoreDumpDirectory /tmp
<IfModule mpm_prefork_module>
  StartServers {POOL}
  MinSpareServers {POOL}
  MaxSpareServers {POOL}
  MaxRequestWorkers {POOL}
</IfModule>
"""
MUTEX_DIR = "/var/run/apache2/pagespeed_child_exit"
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
# A child that starts while the test holds the lock on the directory of the
# optimizer's cache waits for it when it opens the cache, five seconds at most
# (kVolumeOpenLockStartupWaitMs). It tries for each virtual host, but not again
# within a quarter of a second after a wait. On a busy machine the virtual
# hosts take longer than that, and it waits a second time. Then come the ten
# seconds that every child gets.
START_WAITS_S = 2 * 5.0
# The virtual host, pages and requests of the second case.
STOP_HOST = "stop-during-request.example.com"
STOP_SITE = "/etc/apache2/sites-enabled/zz-pagespeed-stop-during-request.conf"
STOP_DOCS = "/var/www/html/stop_during_request"
STOP_REQUESTS = 6
STOP_ROUNDS = int(os.environ.get("PAGESPEED_STOP_ROUNDS", "3"))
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


def _need_control_of_apache() -> None:
    """Skips only where the setup says that a test cannot restart its Apache.
    Elsewhere a missing sudo is a failure, so that these tests cannot
    disappear unnoticed."""
    reason = os.environ.get("PAGESPEED_NO_APACHE_RESTART")
    if reason:
        pytest.skip(f"a test cannot restart Apache in this setup: {reason}")
    _sudo("true")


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


def _wait_until_gone(pids: Set[int], limit: float = EXIT_S) -> Set[int]:
    """Those of `pids` that are still children of Apache after `limit` seconds."""
    deadline = time.monotonic() + limit
    while pids & _children() and time.monotonic() < deadline:
        time.sleep(0.1)
    return pids & _children()


def _log() -> str:
    path = os.environ.get("PAGESPEED_APACHE_ERROR_LOG", "/var/log/apache2/error.log")
    return _sudo("cat", path)


def _get(timeout: float = 8.0, host: str = VARIANTS_HOST, page: str = PAGE) -> int:
    port = int(os.environ.get("PAGESPEED_SECONDARY_PORT", "8081"))
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=timeout)
    with contextlib.closing(connection):
        connection.request("GET", page, headers={"Host": host})
        response = connection.getresponse()
        response.read()
        return response.status


def _wait_until_serving(host: str = VARIANTS_HOST, page: str = PAGE) -> None:
    deadline = time.monotonic() + 30
    while time.monotonic() < deadline:
        with contextlib.suppress(*NO_ANSWER):
            if _get(host=host, page=page) == 200:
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


def _threads_on_the_pipe(children: Set[int]) -> Set[Tuple[int, int]]:
    """(process, thread) of those that wait in open() for a named pipe's other end."""
    script = "for f in " + " ".join(f"/proc/{p}/task/*/wchan" for p in children)
    script += "; do echo \"$f $(cat $f 2>/dev/null)\"; done"
    out = _sudo("-u", "www-data", "bash", "-c", script, check=False)
    waiting = [line.split()[0].split("/") for line in out.splitlines()
               if line.endswith(" wait_for_partner")]
    return {(int(path[2]), int(path[4])) for path in waiting}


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


@contextlib.contextmanager
def _background_threads_held(files: List[str], where: str) -> Iterator[Set[int]]:
    """The workers, each with a background thread that waits on a pipe for `files`.

    No main thread waits on it. One would in a child that serves its first
    request now, so then the pipes go, which lets it go on, and it starts again.
    """
    for _ in range(5):
        workers = _workers()
        with _pipes(files):
            deadline = time.monotonic() + 4 * TICK_S
            while time.monotonic() < deadline:
                time.sleep(1)
                # A request posts the tick that is due by now.
                _warm()
                waiting = _threads_on_the_pipe(workers)
                main = [pid for pid, tid in waiting if pid == tid]
                if main:
                    print(f"{where}: main threads on the pipe, once more: {main}")
                    break
                if {pid for pid, _ in waiting} == workers:
                    yield workers
                    return
    pytest.fail(f"TEST SETUP: {where}: not every child has only a background thread "
                f"on the pipe: {len(workers)} children, waiting: {sorted(waiting)}")


@pytest.fixture
def apache() -> Iterator[None]:
    """Apache with the settings reader on and freed memory overwritten."""
    _need_control_of_apache()
    _refuse_company()
    # `stop` signals the number in the pid file: see that it is an Apache.
    _parent_from_pid_file()
    # CoreDumpDirectory lets the children's owner read what a thread waits in.
    sites = _sudo("grep", "-rl", MODE_LINE, SITES).split()
    add = f"s|^ *{MODE_LINE}$|&\\n  {MARK}\\n  ModPagespeedAgentOptimize on|"
    try:
        _write(CONF_DROPIN, FIXED_POOL)
        _sudo("sed", "-i", add, *sites)
        _sudo("bash", "-c", f"echo '{ENV_LINE}' >> {ENVVARS}")
        _restart_from_scratch()
        yield
    finally:
        _sudo("rm", "-f", CONF_DROPIN)
        _sudo("sed", "-i", f"/{MARK}/,+1d", *sites)
        _sudo("sed", "-i", f"/^{ENV_LINE}$/d", ENVVARS)
        _restart_from_scratch()


def _restart_from_scratch(host: str = VARIANTS_HOST, page: str = PAGE) -> None:
    """Stop and start: the environment of a running master does not change."""
    global _started
    _started = None
    # By name and not from the pid file: after a signal from a test the server
    # can be on its way out, without one.
    found = subprocess.run(["pgrep", "-x", "apache2"], stdout=subprocess.PIPE).stdout
    server = RunningServer(map(int, found.split()))
    _sudo(_ctl(), "stop", check=False)
    server.wait_until_gone()
    _sudo(_ctl(), "start")
    _wait_until_serving(host, page)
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
            crashes = len(CRASH.findall(_log()))
            with _background_threads_held(files, where) as old:
                # A request that waits on the pipe gets no answer at all while
                # the pipes are there, so a slow answer is not taken for one.
                try:
                    status = _get()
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


# What httpd, or an operator, sends to a server process to steer it.
STEERING = tuple(
    getattr(signal, name)
    for name in ("SIGTERM", "SIGHUP", "SIGINT", "SIGUSR1", "SIGWINCH")
    if hasattr(signal, name)
)


def _threads(pid: int) -> List[Tuple[int, str, int]]:
    """(thread id, name, blocked signals) of the background threads of `pid`."""
    threads = []
    for path in glob.glob(f"/proc/{pid}/task/[0-9]*/status"):
        try:
            with open(path, encoding="utf-8") as f:
                status = dict(line.rstrip("\n").split(":\t", 1) for line in f if ":\t" in line)
        except OSError:  # the thread ended
            continue
        if int(status["Pid"]) != pid:
            threads.append((int(status["Pid"]), status["Name"], int(status["SigBlk"], 16)))
    return threads


def _workers() -> Set[int]:
    """The children that serve requests, once each has opened the cache.

    Children that start together open it one after the other. The two threads
    of the cache library have no name of their own, so that of the process. A
    child without them is a helper of Apache that serves no request.
    """
    deadline = time.monotonic() + 60
    while True:
        _warm()
        workers = set()
        for pid in _children():
            names = [name for _, name, _ in _threads(pid)]
            maps = _sudo("-u", "www-data", "cat", f"/proc/{pid}/maps", check=False)
            if "libpagespeed.so" in maps and names.count("apache2") >= 2:
                workers.add(pid)
        if len(workers) == POOL:
            return workers
        if time.monotonic() > deadline:
            others = [(pid, _threads(pid), _sudo("cat", f"/proc/{pid}/cmdline", check=False))
                      for pid in _children() - workers]
            pytest.fail(f"TEST SETUP: {len(workers)} of {POOL} children opened the cache; "
                        f"the others: {others}")
        time.sleep(0.5)


def _terminate_threads(threads: List[Tuple[int, int]]) -> None:
    """SIGTERM to each (process, thread), in this order, at once."""
    script = (
        "import ctypes, sys; ids = list(map(int, sys.argv[1:])); libc = ctypes.CDLL(None); "
        "[libc.tgkill(pid, tid, 15) for pid, tid in zip(ids[::2], ids[1::2])]"
    )
    _sudo("python3", "-I", "-c", script, *(str(number) for ids in threads for number in ids))


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.requires_fixture("daemon_arm", "daemon_html_report")
@pytest.mark.slow
@pytest.mark.timeout(300)
def test_no_background_thread_takes_a_signal_of_the_server(apache: None) -> None:
    """The signals that steer a server process reach its main thread only.

    Under the prefork MPM the handler of SIGTERM ends the process. On a
    background thread it would do so while the main thread goes on, and a
    second signal would end the process twice, at the same time.
    """
    _wait_until_serving()
    before = len(_log())
    children = _workers()
    # The parent too: it opens the module's own cache.
    parent = int(_master())
    threads = {pid: _threads(pid) for pid in [parent, *children]}
    for pid in threads:
        kind = "parent" if pid == parent else "child"
        for tid, name, blocked in sorted(threads[pid]):
            print(f"{kind} {pid} thread {tid} {name!r} SigBlk {blocked:016x}")
    open_to = [
        f"process {pid} thread {tid} {name!r}: {signal.Signals(number).name}"
        for pid in threads
        for tid, name, blocked in threads[pid]
        for number in STEERING
        if not blocked & 1 << number - 1
    ]
    # Straight to a thread, as the kernel may do with a signal for the process.
    _terminate_threads([(pid, tid) for pid in children for tid, _, _ in threads[pid]])
    time.sleep(1.0)
    gone = children - _children()

    # And then one for the main thread, which must end the child, once.
    _restart_from_scratch()
    children = _workers()
    _terminate_threads(
        [(pid, tid) for pid in children for tid in [*(t[0] for t in _threads(pid)), pid]])
    left = _wait_until_gone(children)
    # The master reports how a child ended when it next looks.
    time.sleep(1.5)
    _restart_from_scratch()
    log = _log()[before:]
    ends = re.findall(r"\[pid (\d+)[^\n]*Shutting down PageSpeed child", log)
    twice = sorted({pid for pid in ends if ends.count(pid) > 1})
    crashes = CRASH.findall(log)
    assert not (open_to or gone or left or twice or crashes), (
        f"children ended by a signal to a background thread: {sorted(gone)}; still there "
        f"after {EXIT_S} s: {sorted(left)}; ended twice: {twice}; {len(crashes)} crashed: "
        f"{sorted(set(crashes))}; signals not blocked: {open_to}")


@contextlib.contextmanager
def _children_wait_before_the_module(workers: Set[int]) -> Iterator[None]:
    """New children wait before httpd calls the modules' child_init hooks.

    They open the file of the accept lock there: it is a named pipe now.
    """
    files = _sudo("bash", "-c", f"ls {MUTEX_DIR}/*").split()
    assert len(files) == 1, f"TEST SETUP: the accept lock's file: {files}"
    _sudo("mv", files[0], files[0] + ".real")
    _sudo("mkfifo", "-m", "666", files[0])
    try:
        yield
    finally:
        end = os.open(files[0], os.O_RDONLY | os.O_NONBLOCK)
        _sudo("mv", files[0] + ".real", files[0])
        time.sleep(0.3)
        os.close(end)


@contextlib.contextmanager
def _children_wait_in_the_module(workers: Set[int]) -> Iterator[None]:
    """New children wait in this module's child_init hook, see START_WAITS_S.

    They take a lock on the directory of the optimizer's cache there.
    """
    maps = _sudo("-u", "www-data", "cat", f"/proc/{min(workers)}/maps")
    shared = {line.split(None, 5)[5] for line in maps.splitlines() if " rw-s " in line and "/" in line}
    dirs = {str(up) for path in shared if path.startswith("/") and not path.startswith("/dev")
            for up in list(pathlib.PurePath(path).parents)[:3]} - {"/"}
    assert dirs, f"TEST SETUP: no shared files in {maps}"
    script = (
        "import fcntl, os, sys; "
        "[fcntl.flock(os.open(d, os.O_RDONLY), fcntl.LOCK_EX) for d in sys.argv[1:]]; "
        "print('held', flush=True); sys.stdin.read()"
    )
    with subprocess.Popen(["sudo", "-n", "python3", "-I", "-c", script, *sorted(dirs)],
                          stdin=subprocess.PIPE, stdout=subprocess.PIPE) as holder:
        assert holder.stdout.readline() == b"held\n"
        yield
        holder.stdin.close()


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.requires_fixture("daemon_arm", "daemon_html_report")
@pytest.mark.slow
@pytest.mark.timeout(600)
@pytest.mark.parametrize("number", [signal.SIGTERM, SIGHUP], ids=["SIGTERM", "SIGHUP"])
@pytest.mark.parametrize(
    "waiting, limit",
    [(_children_wait_before_the_module, EXIT_S),
     (_children_wait_in_the_module, START_WAITS_S + EXIT_S)],
    ids=["before_the_module", "in_the_module"])
def test_child_that_is_starting_ends_cleanly(
        apache: None, waiting: Any, limit: float, number: int) -> None:
    """A child has the parent's complete objects at first, and makes them its own.

    A signal that ends it halfway through that is held until it is done.
    before_the_module is a guard: it has never failed, in_the_module has.
    """
    _sudo("mkdir", "-p", MUTEX_DIR)
    _write(CONF_DROPIN, FIXED_POOL + f"Mutex flock:{MUTEX_DIR} mpm-accept\n")
    _restart_from_scratch()
    before = len(_log())
    for _ in range(3):
        workers = _workers()
        old = _children()
        with waiting(workers):
            _terminate_threads([(pid, pid) for pid in workers])
            deadline = time.monotonic() + 15
            while not _children() - old:
                assert time.monotonic() < deadline, "TEST SETUP: no new child"
                time.sleep(0.05)
            time.sleep(0.5)
            starting = _children() - old
            ready = {pid for pid in starting
                     if [name for _, name, _ in _threads(pid)].count("apache2") >= 2}
            assert starting and not ready, f"TEST SETUP: of {starting}, {ready} have started"
            _sudo("kill", f"-{int(number)}", *map(str, starting), check=False)
            left = _wait_until_gone(starting, limit)
        # The master reports how a child ended when it next looks.
        time.sleep(1.5)
        _restart_from_scratch()
        crashes = CRASH.findall(_log()[before:])
        assert not crashes, f"{len(crashes)} crashed: {crashes[0]}"
        assert not left, f"children still there after {limit} s: {sorted(left)}"


class _SlowOrigin(http.server.ThreadingHTTPServer):
    """Holds every request for a stylesheet until release(), but /quick at once."""

    daemon_threads = True

    def __init__(self) -> None:
        super().__init__(("127.0.0.1", 0), _SlowHandler)
        self._lock = threading.Lock()
        self._held: Set[str] = set()
        self._go = threading.Event()

    def hold(self, path: str) -> None:
        with self._lock:
            self._held.add(path)
            go = self._go
        if not path.startswith("/quick"):
            go.wait(60)

    def held(self, prefix: str) -> int:
        with self._lock:
            return sum(path.startswith(prefix) for path in self._held)

    def forget(self) -> None:
        with self._lock:
            self._held.clear()

    def release(self) -> None:
        with self._lock:
            self._go.set()
            self._go = threading.Event()


class _SlowHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self) -> None:
        self.server.hold(self.path)
        body = b".a { color: red; }\n"
        with contextlib.suppress(OSError):  # the child that asked is gone
            self.send_response(200)
            self.send_header("Content-Type", "text/css")
            self.send_header("Cache-Control", "max-age=600")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    def log_message(self, *args: object) -> None:
        pass


def _write(path: str, text: str) -> None:
    subprocess.run(
        ["sudo", "-n", "tee", path],
        input=text.encode(),
        stdout=subprocess.DEVNULL,
        timeout=60,
        check=True,
    )


@pytest.fixture
def slow_origin() -> Iterator[_SlowOrigin]:
    """Apache with a virtual host whose stylesheets come from a slow origin."""
    _need_control_of_apache()
    if "prefork" not in _sudo(_ctl(), "-V"):
        pytest.skip("only a prefork child ends in the middle of a request")
    _refuse_company()
    _parent_from_pid_file()
    page = "/stop_during_request/plain.html"
    origin = _SlowOrigin()
    threading.Thread(target=origin.serve_forever, daemon=True).start()
    try:
        _sudo("mkdir", "-p", STOP_DOCS)
        _write(f"{STOP_DOCS}/plain.html", "<html><body>plain</body></html>\n")
        _write(
            STOP_SITE,
            f"""<VirtualHost *:{os.environ.get("PAGESPEED_SECONDARY_PORT", "8081")}>
  ServerName {STOP_HOST}
  DocumentRoot "/var/www/html"
  ModPagespeed on
  ModPagespeedFileCachePath "/var/cache/mod_pagespeed"
  ModPagespeedBlockingRewriteKey psatest
  ModPagespeedRewriteLevel PassThrough
  ModPagespeedEnableFilters rewrite_css
  ModPagespeedFetcherTimeoutMs 30000
  ModPagespeedDomain http://slow.example.com
  ModPagespeedMapOriginDomain http://127.0.0.1:{origin.server_port} http://slow.example.com
</VirtualHost>
""",
        )
        _sudo("bash", "-c", f"echo '{ENV_LINE}' >> {ENVVARS}")
        _restart_from_scratch(STOP_HOST, page)
        yield origin
    finally:
        origin.release()
        _sudo("rm", "-rf", STOP_SITE, STOP_DOCS)
        _sudo("sed", "-i", f"/^{ENV_LINE}$/d", ENVVARS)
        _restart_from_scratch("localhost", "/")
        origin.shutdown()
        origin.server_close()


def _start_blocking_request(page: str) -> None:
    def run() -> None:
        port = int(os.environ.get("PAGESPEED_SECONDARY_PORT", "8081"))
        connection = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
        headers = {"Host": STOP_HOST, "X-PSA-Blocking-Rewrite": "psatest"}
        with contextlib.closing(connection), contextlib.suppress(*NO_ANSWER):
            connection.request("GET", page, headers=headers)
            connection.getresponse().read()

    threading.Thread(target=run, daemon=True).start()


def _alive(pids: Set[int]) -> Set[int]:
    """Those of `pids` that still run, also when their parent has ended."""
    out = subprocess.run(["ps", "-eo", "pid=,stat="], stdout=subprocess.PIPE, timeout=15)
    rows = [line.split() for line in out.stdout.decode().splitlines()]
    return pids & {int(pid) for pid, stat in rows if not stat.startswith("Z")}


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.slow
@pytest.mark.timeout(600 + 10 * STOP_ROUNDS)
@pytest.mark.parametrize("name, number", [("stop", signal.SIGTERM), ("restart", SIGHUP)])
def test_child_ends_cleanly_during_a_request(
    slow_origin: _SlowOrigin, name: str, number: int
) -> None:
    for turn in range(STOP_ROUNDS):
        where = f"{name}, round {turn}"
        # Names of its own for every round: a fetch that fails is remembered.
        key = f"{name}-{turn}-{time.time_ns()}"
        for i in range(STOP_REQUESTS):
            head = f'<link rel="stylesheet" href="http://slow.example.com/{key}-{i}.css">'
            # Half of the pages are longer than one flush window, so that the
            # request waits in a flush and not at the end of the page.
            body = "<p>text</p>" * (200 if i % 2 else 120000)
            _write(
                f"{STOP_DOCS}/{key}-{i}.html",
                f"<html><head>{head}</head><body>{body}</body></html>\n",
            )
            _start_blocking_request(f"/stop_during_request/{key}-{i}.html")
        deadline = time.monotonic() + 20
        while slow_origin.held(f"/{key}") < STOP_REQUESTS and time.monotonic() < deadline:
            time.sleep(0.05)
        held = slow_origin.held(f"/{key}")
        assert held == STOP_REQUESTS, f"TEST SETUP: {where}: {held} requests wait"
        before = len(_log())
        old = _children()
        started = time.monotonic()
        _signal_master(int(number))
        while _alive(old) and time.monotonic() - started < EXIT_S:
            time.sleep(0.05)
        left = _alive(old)
        took = time.monotonic() - started
        slow_origin.release()
        # The master reports how a child ended when it next looks.
        time.sleep(1.5)
        log = _log()[before:]
        print(f"{where}: {len(old)} children gone after {took:.2f} s")
        new = CRASH.findall(log)
        assert not new, f"{where}: {len(new)} of {len(old)} children crashed: {new[0]}"
        assert not left, f"{where}: children still there after {EXIT_S} s: {sorted(left)}"
        assert "sending a SIGKILL" not in log, f"{where}: Apache had to kill a child"
        page = "/stop_during_request/plain.html"
        if number == signal.SIGTERM:
            _restart_from_scratch(STOP_HOST, page)
        else:
            _wait_until_serving(STOP_HOST, page)


@pytest.mark.apache_only
@pytest.mark.requires_module
@pytest.mark.slow
@pytest.mark.timeout(600)
def test_cache_outlives_a_stop_with_an_open_connection(slow_origin: _SlowOrigin) -> None:
    """A child that waits on an open connection ends without closing the cache."""
    key = f"quick-{time.time_ns()}"
    page = f"/stop_during_request/{key}.html"
    head = f'<link rel="stylesheet" href="http://slow.example.com/{key}.css">'
    _write(f"{STOP_DOCS}/{key}.html", f"<html><head>{head}</head><body></body></html>\n")
    port = int(os.environ.get("PAGESPEED_SECONDARY_PORT", "8081"))
    headers = {"Host": STOP_HOST, "X-PSA-Blocking-Rewrite": "psatest"}

    def rewritten(connection: http.client.HTTPConnection) -> bool:
        connection.request("GET", page, headers=headers)
        text = connection.getresponse().read().decode()
        return f"{key}.css.pagespeed.cf." in text

    first = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
    with contextlib.closing(first):
        assert rewritten(first), "TEST SETUP: the page is not optimized"
        assert first.sock is not None, "TEST SETUP: the connection is closed"
        assert slow_origin.held(f"/{key}") == 1, "TEST SETUP: no fetch of the stylesheet"
        # Stops at once; `first` stays open meanwhile.
        _restart_from_scratch(STOP_HOST, "/stop_during_request/plain.html")
    slow_origin.forget()
    second = http.client.HTTPConnection("127.0.0.1", port, timeout=40)
    with contextlib.closing(second):
        assert rewritten(second)
    assert slow_origin.held(f"/{key}") == 0, "the stylesheet was fetched again"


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


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
