#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""What the admin console reads from the server: counters that tell harmless
drops and fetches from failures, the start of the server, and the cache entry
of a URL of another host.
"""

import json
import os
import pathlib
import subprocess
import time
import urllib.parse

import pytest

from pagespeed_test_framework import assert_http_status
from pagespeed_test_framework.server_gone import RunningServer

SECONDARY = "secondary.example.com"
MISSING = "/mod_pagespeed_example/no_such_original_for_console_test.png.pagespeed.ce.0.png"
# An icon directory with one entry. SVG goes the same way, but a server
# without a caching rule for it keeps the module from trying.
ICO = b"\0\0\1\0\1\0" b"\x10\x10\0\0\1\0\x20\0\4\0\0\0\x16\0\0\0" b"data"

# A main server and a virtual host with one name and different settings.
SAME_NAME_CONF = """ServerName {name}
ModPagespeedEnableCachePurge on
<VirtualHost *:80 *:{port}>
  ServerName {name}
  DocumentRoot "/var/www/html"
  ModPagespeedCssInlineMaxBytes 1234
  ModPagespeedEnableCachePurge off
</VirtualHost>
"""


def _stats(client, server_config):
    response = client.get(f"{server_config.global_admin_path}/stats_json")
    assert_http_status(response, 200)
    return json.loads(response.text)["variables"]


def _wait_until(condition, what, timeout=60.0):
    deadline = time.monotonic() + timeout
    while not condition():
        assert time.monotonic() < deadline, f"timed out: {what}"
        time.sleep(0.25)


def _changed(client, server_config, name, since):
    try:
        return _stats(client, server_config)[name] != since[name]
    except (OSError, AssertionError):
        return False


def _require_apache_control():
    try:
        sudo = subprocess.run(["sudo", "-n", "true"], capture_output=True)
        have_sudo = sudo.returncode == 0
    except OSError:
        have_sudo = False
    if not have_sudo:
        pytest.skip("passwordless sudo required to drive apachectl")


def _sudo(*command, **kwargs):
    r = subprocess.run(
        ["sudo", "-n", *command], capture_output=True, text=True, timeout=120, **kwargs
    )
    assert r.returncode == 0, r.stderr


def _apache_control(command):
    _sudo(os.environ.get("PAGESPEED_APACHE_CTL", "apache2ctl"), command)


def _reload_apache(client, server_config):
    old = _stats(client, server_config)
    _apache_control("graceful")
    _wait_until(
        lambda: _changed(client, server_config, "server_reload_generation", old),
        "the new configuration answers",
    )


@pytest.mark.requires_stats
@pytest.mark.not_iis
@pytest.mark.not_envoy
class TestConsoleCounters:
    def test_a_missing_original_of_an_old_address_is_counted_apart(
        self, client, server_config
    ):
        old = _stats(client, server_config)
        assert_http_status(client.get(MISSING), 404)
        name = "num_resource_fetches_original_gone"
        _wait_until(
            lambda: _stats(client, server_config)[name] > old[name], f"{name} rises"
        )

    @pytest.mark.requires_fixture("doc_root_scratch")
    def test_an_icon_is_not_an_unknown_image(self, client, server_config, doc_root):
        scratch = doc_root / "cache_flush" / f"ico_{os.getpid()}_{time.time_ns()}"
        scratch.mkdir()
        try:
            (scratch / "a.ico").write_bytes(ICO)
            (scratch / "page.html").write_text(
                '<html><head></head><body><img src="a.ico"></body></html>'
            )
            old = _stats(client, server_config)
            new = "image_rewrites_dropped_unsupported_format"
            unknown = "image_rewrites_dropped_mime_type_unknown"
            path = f"/cache_flush/{scratch.name}/page.html?PageSpeedFilters=rewrite_images,debug"

            for _ in range(120):
                response = client.get(path)
                assert_http_status(response, 200)
                now = _stats(client, server_config)
                if now[new] > old[new]:
                    break
                time.sleep(0.25)
            moved = {k: v - old.get(k, 0) for k, v in now.items() if v != old.get(k, 0)}
            assert now[new] > old[new], f"{response.text}\nmoved: {moved}"
            assert _stats(client, server_config)[unknown] == old[unknown]
        finally:
            for f in scratch.iterdir():
                f.unlink()
            scratch.rmdir()

    def test_the_server_start_and_its_processes(self, client, server_config):
        stats = _stats(client, server_config)
        assert 0 < stats["server_start_ms"] <= time.time() * 1000
        assert stats["server_start_ms"] <= stats["process_start_ms"] + 1000
        assert stats["server_reload_generation"] >= 0
        assert stats["child_start_count"] >= 1

    @pytest.mark.apache_only
    def test_a_graceful_restart_is_told_from_a_start(self, client, server_config):
        _require_apache_control()
        generation = "server_reload_generation"
        before = _stats(client, server_config)
        apache = RunningServer.of_pid_file("/var/run/apache2/apache2.pid")
        assert apache.ports, "TEST SETUP: no Apache that listens in the pid file"
        _apache_control("stop")
        apache.wait_until_gone()
        _apache_control("start")
        _wait_until(
            lambda: _changed(client, server_config, "server_start_ms", before),
            "the new server answers",
        )
        old = _stats(client, server_config)
        assert old[generation] == 0
        assert old["server_start_ms"] > before["server_start_ms"]

        _reload_apache(client, server_config)
        new = _stats(client, server_config)
        assert new[generation] == 1
        assert new["server_start_ms"] == old["server_start_ms"]
        assert new["process_start_ms"] > old["process_start_ms"]


@pytest.mark.requires_stats
@pytest.mark.requires_secondary
@pytest.mark.requires_fixture("secondary_vhosts")
class TestLookupOfAnotherHost:
    def _lookup(self, client, admin_path, url):
        return client.get(f"{admin_path}/cache?url={urllib.parse.quote(url, safe='')}")

    def _value(self, response):
        assert_http_status(response, 200)
        prefix, _, body = response.text.partition("\n")
        assert prefix == ")]}"
        return json.loads(body)

    # The key says which settings were used. The partitions are text that
    # differs from process to process.
    def _key(self, answer):
        return answer["value"].partition("\npartitions")[0]

    def test_the_whole_server_answers_as_the_host_itself(
        self, client, vhost_client, server_config
    ):
        host = vhost_client(SECONDARY)
        url = f"{host.base_url}/mod_pagespeed_example/styles/yellow.css"
        own = self._value(self._lookup(host, server_config.admin_path, url))
        whole = self._value(self._lookup(client, server_config.global_admin_path, url))
        assert "Metadata cache key:" in own["value"]

        assert self._key(whole) == self._key(own)
        assert whole["site"] == SECONDARY
        assert "site" not in own

    @pytest.mark.apache_only
    def test_a_virtual_host_goes_before_a_main_server_of_the_same_name(
        self, client, vhost_client, server_config
    ):
        _require_apache_control()
        sites = "/etc/apache2/sites-enabled"
        if not os.path.isdir(sites):
            pytest.skip(f"needs {sites}")
        name = "same-name.example.com"
        host = vhost_client(name)
        conf = f"{sites}/zz-console-same-name-test.conf"
        try:
            _sudo("tee", conf, input=SAME_NAME_CONF.format(name=name, port=host.proxy_port))
            _reload_apache(client, server_config)
            url = f"{host.base_url}/mod_pagespeed_example/styles/yellow.css"
            own = self._value(self._lookup(host, server_config.admin_path, url))
            whole = self._value(self._lookup(client, server_config.global_admin_path, url))
            assert "Metadata cache key:" in own["value"]
            assert self._key(whole) == self._key(own)
            assert whole["site"] == name

            # The main server allows this, the virtual host does not.
            response = client.post(
                f"{server_config.global_admin_path}/cache"
                f"?url={urllib.parse.quote(url, safe='')}&Delete",
                data="",
                headers={"X-Requested-With": "XMLHttpRequest"},
            )
            assert_http_status(response, 403)
            assert "for the host of this URL" in response.text
        finally:
            _sudo("rm", "-f", conf)
            _reload_apache(client, server_config)

    # A new process knows of a flush for a site only once it has read that
    # site's flush file.  The console is the first to ask it for the site.
    @pytest.mark.apache_only
    @pytest.mark.requires_fixture("cache_flush")
    def test_a_new_process_knows_of_a_flush_before_the_host_is_asked(
        self, client, vhost_client, server_config
    ):
        _require_apache_control()
        cache_dir = os.environ.get("PAGESPEED_SECONDARY_CACHE_DIR")
        assert cache_dir, "PAGESPEED_SECONDARY_CACHE_DIR is not set"
        pathlib.Path(cache_dir, "cache.flush").touch()
        _reload_apache(client, server_config)

        host = vhost_client(SECONDARY)
        url = f"{host.base_url}/mod_pagespeed_example/styles/yellow.css"
        whole = self._value(self._lookup(client, server_config.global_admin_path, url))
        own = self._value(self._lookup(host, server_config.admin_path, url))
        assert "Metadata cache key:" in own["value"]
        assert self._key(whole) == self._key(own)

    def test_a_host_that_is_not_configured_is_refused(self, client, server_config):
        response = self._lookup(
            client, server_config.global_admin_path, "http://not-configured.example.net/a.css"
        )
        assert_http_status(response, 404)
        assert json.loads(response.text)["reason"] == "host_not_configured"

    def test_an_unplugged_host_is_not_looked_up(self, client, server_config):
        response = self._lookup(
            client, server_config.global_admin_path,
            "http://pagespeed-unplugged.example.com/a.css",
        )
        assert_http_status(response, 404)
        assert json.loads(response.text)["reason"] == "site_not_active"

    def test_a_host_does_not_see_another_host(self, vhost_client, server_config):
        response = self._lookup(
            vhost_client(SECONDARY), server_config.admin_path,
            "http://pagespeed-on.example.com/a.css",
        )
        assert_http_status(response, 403)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
