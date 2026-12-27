#!/usr/bin/env python3
# Copyright 2024 Google LLC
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

"""Defensive regression test for worker leaks across nginx reloads.

nginx is NOT affected by the Cyclone HitTracker thread-leak bug that hit Apache
(Apache's pagespeed_child_exit() only reset the factory on PoolDestroyed(); the
nginx port stops the thread on the normal child-exit path). This test exists to
LOCK IN that correct behaviour so a future change cannot reintroduce the leak on
nginx the way it existed on Apache.

What it does
------------
It starts an nginx of its own with a small configuration and two workers. The
master reads its configuration again at every reload; with the large one of the
test server that alone takes seconds each time. It loops 20 times:
  1. issue a few pagespeed-enabled requests (so each worker touches the Cyclone
     cache and starts its HitTracker flush thread),
  2. send SIGHUP to the master (graceful reload) and wait for new workers,
  3. assert every OLD worker PID exits within a bounded timeout,
  4. assert the live worker count returns to worker_processes,
and finally asserts summed worker RSS stayed within a tolerance band (no
monotonic growth from accumulating stuck workers).

A leak (old worker that never exits) is the failure signal: a survivor PID, a
worker count above worker_processes, or RSS growth beyond the tolerance band.

The second test reloads the test server itself, once.

Environment
-----------
Runs only on nginx and self-skips unless run_nginx_tests.sh exports:
  PAGESPEED_NGINX_BINARY, PAGESPEED_NGINX_CONFIG_FILE - for the first test
  PAGESPEED_NGINX_PID_FILE                            - for the second test
"""

import os
import re
import signal
import socket
import subprocess
import time
import urllib.request
from typing import List, Set

import pytest

RELOAD_CYCLES = 20
WORKERS = 2

# Per-cycle budget for the master to read its configuration and start workers.
RELOAD_TIMEOUT_S = 30.0

# Per-cycle budget for old workers to exit once new ones run. Generous so the
# assertion is robust to nginx's graceful worker shutdown (old workers finish
# in-flight requests then exit), not an instant snapshot.
WORKER_EXIT_TIMEOUT_S = 20.0
WORKER_EXIT_POLL_S = 0.25

# Tolerance for summed-worker-RSS growth after the first reload. A leak would
# show unbounded growth (each cycle adds a stuck worker's full RSS); a healthy
# server stays within normal heap jitter.
RSS_GROWTH_TOLERANCE = 0.15  # 15%


def _master_pid() -> int:
    pid_file = os.environ.get("PAGESPEED_NGINX_PID_FILE", "")
    with open(pid_file, "r") as f:
        return int(f.read().strip())


def _worker_pids(master_pid: int) -> Set[int]:
    """Return nginx worker PIDs: nginx processes whose PPID is the master."""
    workers: Set[int] = set()
    try:
        out = _ps()
    except OSError:
        return workers
    for pid, ppid, comm in out:
        if ppid == master_pid and "nginx" in comm:
            workers.add(pid)
    return workers


def _ps():
    res = subprocess.run(
        ["ps", "-eo", "pid=,ppid=,comm="],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
        timeout=15,
    )
    rows = []
    for line in res.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) < 3:
            continue
        try:
            rows.append((int(parts[0]), int(parts[1]), parts[2].strip()))
        except ValueError:
            continue
    return rows


def _worker_rss_kb(worker_pids: Set[int]) -> int:
    """Summed RSS (KB) of the given worker PIDs, read from /proc."""
    total = 0
    for pid in worker_pids:
        try:
            with open(f"/proc/{pid}/statm", "r") as f:
                # statm: size resident shared ... in pages
                resident_pages = int(f.read().split()[1])
            total += resident_pages * (os.sysconf("SC_PAGE_SIZE") // 1024)
        except (FileNotFoundError, ValueError, IndexError, OSError):
            continue
    return total


def _send_sighup(master_pid: int) -> None:
    os.kill(master_pid, signal.SIGHUP)


def _wait_for_pids_to_exit(
    pids: Set[int], master_pid: int, timeout_s: float
) -> Set[int]:
    deadline = time.time() + timeout_s
    survivors = set(pids)
    while survivors and time.time() < deadline:
        time.sleep(WORKER_EXIT_POLL_S)
        survivors = pids & _worker_pids(master_pid)
    return survivors


def _wait_until(condition, timeout_s: float) -> bool:
    deadline = time.time() + timeout_s
    while not condition():
        if time.time() > deadline:
            return False
        time.sleep(0.05)
    return True


class _SmallNginx:
    """An nginx of the test's own; `master` is the pid of its master process."""

    def __init__(self, root, binary: str, load_module: str):
        self.log = root / "error.log"
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        (root / "www").mkdir()
        (root / "www" / "index.html").write_text(
            "<html><head><link rel='stylesheet' href='a.css'></head>"
            "<body>  <p>text</p>  </body></html>"
        )
        (root / "www" / "a.css").write_text(".a  {  color : red ;  }\n")
        conf = root / "nginx.conf"
        user = "user root;" if os.geteuid() == 0 else ""
        conf.write_text(f"""
{load_module}
{user}
worker_processes {WORKERS};
pid {root}/nginx.pid;
error_log {self.log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  types {{ text/html html; text/css css; }}
  client_body_temp_path {root}/t1; proxy_temp_path {root}/t2;
  fastcgi_temp_path {root}/t3; uwsgi_temp_path {root}/t4;
  scgi_temp_path {root}/t5;
  pagespeed on;
  pagespeed FileCachePath {root}/cache;
  pagespeed FileCacheSizeKb 102400;
  pagespeed LogDir {root}/logs;
  pagespeed Statistics on;
  server {{
    listen 127.0.0.1:{self.port};
    root {root}/www;
  }}
}}
""")
        self.process = subprocess.Popen(
            [binary, "-p", str(root), "-e", "stderr", "-c", str(conf), "-g",
             "daemon off;"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        self.master = self.process.pid

    def get(self, path: str) -> bytes:
        url = f"http://127.0.0.1:{self.port}{path}"
        with urllib.request.urlopen(url, timeout=30) as response:
            return response.read()

    def warm_workers(self) -> None:
        for path in ("/index.html?PageSpeedFilters=collapse_whitespace", "/a.css") * 3:
            assert self.get(path)

    def stop(self) -> None:
        self.process.terminate()
        self.process.wait(timeout=60)


@pytest.fixture
def small_nginx(tmp_path):
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    with open(conf) as f:
        load_module = "\n".join(re.findall(r"^\s*load_module\s+[^;]+;", f.read(), re.M))
    server = _SmallNginx(tmp_path, binary, load_module)
    yield server
    server.stop()


@pytest.mark.nginx_only
@pytest.mark.process_leak
@pytest.mark.requires_module
@pytest.mark.slow
class TestNginxReloadWorkerLeak:
    """Old nginx workers must exit on SIGHUP reload (no Cyclone thread leak)."""

    def test_nginx_reload_no_worker_leak(self, small_nginx):
        nginx = small_nginx
        assert _wait_until(
            lambda: len(_worker_pids(nginx.master)) == WORKERS, RELOAD_TIMEOUT_S
        ), f"nginx did not start: {nginx.log.read_text()[-2000:]}"

        # RSS is compared from the first reload on. That reload parses the
        # configuration a second time in the master, and every later worker
        # inherits the larger heap: one step, not growth.
        rss: List[int] = []
        for cycle in range(RELOAD_CYCLES):
            nginx.warm_workers()
            old_workers = _worker_pids(nginx.master)

            _send_sighup(nginx.master)
            assert _wait_until(
                lambda: len(_worker_pids(nginx.master) - old_workers) == WORKERS,
                RELOAD_TIMEOUT_S,
            ), f"cycle {cycle}: no {WORKERS} new workers after SIGHUP"

            survivors = _wait_for_pids_to_exit(
                old_workers, nginx.master, WORKER_EXIT_TIMEOUT_S
            )
            assert not survivors, (
                f"cycle {cycle}: old worker PID(s) {sorted(survivors)} still "
                f"alive {WORKER_EXIT_TIMEOUT_S}s after the reload (leaked "
                f"background thread keeps them from exiting)"
            )

            nginx.warm_workers()
            workers = _worker_pids(nginx.master)
            assert len(workers) == WORKERS, (
                f"cycle {cycle}: {len(workers)} live workers, expected {WORKERS}"
            )
            rss.append(_worker_rss_kb(workers))

        growth = (max(rss) - rss[0]) / rss[0]
        assert growth <= RSS_GROWTH_TOLERANCE, (
            f"Summed nginx worker RSS grew {growth * 100:.1f}%, more than "
            f"{RSS_GROWTH_TOLERANCE * 100:.0f}%, after the first reload: {rss} KB"
        )


# Budget for old workers to exit after a reload that follows a refused admin
# POST. An abandoned admin base fetch holds the worker's shutdown drain for
# its full 30 s budget, so a healthy exit lands well inside this.
ADMIN_REFUSAL_WORKER_EXIT_TIMEOUT_S = 20.0


def _master_pid_or_skip() -> int:
    """Returns the nginx master PID, skipping when the lane did not set it."""
    pid_file = os.environ.get("PAGESPEED_NGINX_PID_FILE", "")
    if not pid_file or not os.path.exists(pid_file):
        pytest.skip(
            "PAGESPEED_NGINX_PID_FILE not set/readable; run via "
            "run_nginx_tests.sh"
        )
    try:
        return _master_pid()
    except (OSError, ValueError) as e:
        pytest.skip(f"Could not read nginx master PID: {e}")


@pytest.mark.nginx_only
@pytest.mark.process_leak
@pytest.mark.requires_module
@pytest.mark.slow
class TestNginxAdminPostRefusalReload:
    """A refused admin POST must not hold the worker's shutdown drain."""

    def test_oversized_admin_post_does_not_delay_worker_exit(
        self, client, server_config
    ):
        """An oversized admin POST is refused without stranding its fetch.

        A POST body over the admin limit is answered 413 before the shared
        admin handler runs. The base fetch created for it must be completed
        on that path: an abandoned one keeps a reference until the worker's
        shutdown drain gives up after its full 30 s budget, so a reload
        right after the refusal must still retire the old workers promptly.
        """
        master_pid = _master_pid_or_skip()

        # A body over the module's admin POST limit (8 KB): the request is
        # refused before its shared admin handler runs.
        response = client.post(
            f"{server_config.admin_path}/cache", data="x" * 16384
        )
        assert response.status == 413, (
            f"an oversized admin POST must be refused with 413, got "
            f"status {response.status}: {response.text[:200]!r}"
        )

        pre_reload_workers = _worker_pids(master_pid)
        assert pre_reload_workers, "Expected nginx worker processes"

        _send_sighup(master_pid)

        survivors = _wait_for_pids_to_exit(
            pre_reload_workers,
            master_pid,
            ADMIN_REFUSAL_WORKER_EXIT_TIMEOUT_S,
        )
        assert not survivors, (
            f"old worker PID(s) {sorted(survivors)} still alive "
            f"{ADMIN_REFUSAL_WORKER_EXIT_TIMEOUT_S}s after a reload that "
            f"followed a refused admin POST (an abandoned base fetch holds "
            f"the worker's shutdown drain for its full 30 s budget)"
        )

        # The reload replaced the workers; the server keeps serving.
        time.sleep(0.5)
        assert _worker_pids(master_pid), "Expected new workers after reload"


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
