#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""A server block without FileCachePath is refused with the right message.

With the module on, `nginx -t` says "FileCachePath must be set". Only in
standby does the message add "even for standby", the case that wording is for.
"""

import os
import re
import subprocess

import pytest


def _config_test(tmp_path, mode):
    binary = os.environ.get("PAGESPEED_NGINX_BINARY", "")
    conf = os.environ.get("PAGESPEED_NGINX_CONFIG_FILE", "")
    if not binary or not os.path.exists(conf):
        pytest.skip("run via run_nginx_tests.sh (nginx binary and config)")
    m = re.search(r"^\s*load_module\s+[^;]+;", open(conf).read(), re.M)
    if not m:
        pytest.skip("module not loaded")
    path = tmp_path / "nginx.conf"
    path.write_text(
        f"""{m.group(0)}
worker_processes 1;
pid {tmp_path}/nginx.pid;
error_log {tmp_path}/error.log info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  server {{
    listen 127.0.0.1:65535;
    pagespeed {mode};
  }}
}}
"""
    )
    return subprocess.run(
        [binary, "-p", str(tmp_path), "-e", str(tmp_path / "error.log"),
         "-c", str(path), "-t"],
        capture_output=True, text=True, timeout=60,
    )


def test_module_on_message_is_plain(tmp_path):
    r = _config_test(tmp_path, "on")
    assert r.returncode != 0
    assert re.search(r"FileCachePath must be set(?!, even for standby)", r.stderr)
    assert "even for standby" not in r.stderr


def test_standby_message_mentions_standby(tmp_path):
    r = _config_test(tmp_path, "standby")
    assert r.returncode != 0
    assert "FileCachePath must be set, even for standby" in r.stderr


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
