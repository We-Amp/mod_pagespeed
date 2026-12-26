#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Envoy removes cache files of another cache format when it starts.

Runs an Envoy of its own, on its own cache directory. The cache that is in
use, and cache.flush, stay.

Environment (exported by run_envoy_tests.sh):
    PAGESPEED_ENVOY_BINARY: the Envoy binary with the PageSpeed filter
"""

import os
import re
import shutil
import signal
import socket
import subprocess
import time

import pytest

REMOVED = "Removed old cache file "

CONFIG = """
static_resources:
  listeners:
    - name: listener_http
      address:
        socket_address: {{ address: 127.0.0.1, port_value: {port} }}
      filter_chains:
        - filters:
            - name: envoy.filters.network.http_connection_manager
              typed_config:
                "@type": type.googleapis.com/envoy.extensions.filters.network.http_connection_manager.v3.HttpConnectionManager
                stat_prefix: old_cache_files
                route_config:
                  name: local_route
                  virtual_hosts:
                    - name: local_service
                      domains: ["*"]
                      routes:
                        - match: {{ prefix: "/" }}
                          direct_response: {{ status: 200 }}
                http_filters:
                  - name: envoy.filters.http.pagespeed
                    typed_config:
                      "@type": type.googleapis.com/pagespeed.Decoder
                      key: "x-pagespeed"
                      val: "enabled"
                      file_cache_path: "{cache}"
                  - name: envoy.filters.http.router
                    typed_config:
                      "@type": type.googleapis.com/envoy.extensions.filters.http.router.v3.Router
"""


class Envoy:
    def __init__(self, base, binary):
        self.binary = binary
        self.cache = base / "cache"
        self.cache.mkdir()
        self.conf = base / "envoy.yaml"
        self.log = base / "envoy.log"
        self.process = None
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            self.port = s.getsockname()[1]
        self.conf.write_text(CONFIG.format(port=self.port, cache=self.cache))

    def _answers(self):
        try:
            with socket.create_connection(("127.0.0.1", self.port), timeout=5) as s:
                s.settimeout(5)
                s.sendall(
                    b"GET / HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n"
                )
                return s.recv(12) == b"HTTP/1.1 200"
        except OSError:
            return False

    def start(self):
        with open(self.log, "ab") as log:
            self.process = subprocess.Popen(
                [
                    self.binary, "-c", str(self.conf),
                    "--disable-hot-restart", "--concurrency", "1",
                ],
                stdout=log,
                stderr=subprocess.STDOUT,
            )
        deadline = time.monotonic() + 60
        while not self._answers():
            assert self.process.poll() is None, self.output()[-4000:]
            assert time.monotonic() < deadline, self.output()[-4000:]
            time.sleep(0.2)

    def stop(self):
        if self.process is None:
            return
        process, self.process = self.process, None
        if process.poll() is None:
            process.send_signal(signal.SIGTERM)
            try:
                process.wait(timeout=60)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=30)
                raise

    def output(self):
        return self.log.read_text(errors="replace")

    def volumes(self):
        return {p.name for p in self.cache.glob("cyclone-*.dat")}

    def removed(self, name):
        return any(
            REMOVED in line and name in line for line in self.output().splitlines()
        )


@pytest.fixture
def envoy(tmp_path):
    binary = os.environ.get("PAGESPEED_ENVOY_BINARY", "")
    if not binary:
        pytest.fail("PAGESPEED_ENVOY_BINARY is not set (run_envoy_tests.sh exports it)")
    server = Envoy(tmp_path, binary)
    yield server
    server.stop()


@pytest.mark.envoy_only
@pytest.mark.timeout(300)
def test_start_removes_files_of_another_format(envoy):
    envoy.start()
    envoy.stop()
    volumes = envoy.volumes()
    # The main cache file, and one for small objects when that is on.
    assert volumes, os.listdir(envoy.cache)
    current = min(volumes)
    other = re.sub(r"^cyclone-\d+-", "cyclone-9-", current)
    assert other != current
    shutil.copyfile(envoy.cache / current, envoy.cache / other)
    (envoy.cache / "cache.flush").touch()

    envoy.start()
    assert envoy.volumes() == volumes
    assert envoy.removed(other)
    assert not any(envoy.removed(name) for name in volumes)
    assert (envoy.cache / "cache.flush").exists()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
