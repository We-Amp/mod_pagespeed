#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""A site with PageSpeed unplugged never harms the server or the other sites.

One site has PageSpeed on and one has it unplugged, or the whole server is
unplugged. Both sites answer a file and an HTML page after the start and after a
reload, and no child process ends on a signal.

With the optimizer (PAGESPEED_DAEMON_LANE) the server is connected to the
lane's worker. Starts its own nginx or Apache on its own directory; Apache with
the event and the prefork MPM.
"""

import http.client
import os
import re
import time

import pytest

from system.test_flush_file_is_purge_record import (  # noqa: F401  (server: a fixture)
    Apache,
    Nginx,
    _alive,
    server,
)

MODS_AVAILABLE = "/etc/apache2/mods-available"
SOCKET = os.environ.get("PAGESPEED_DAEMON_SOCKET", "")
VOLUME = os.environ.get("PAGESPEED_DAEMON_VOLUME", "")
HTML = "<!DOCTYPE html><html><head><title>t</title></head><body>one page</body></html>\n"


def _configure(server, whole, other, connected):  # noqa: F811
    """`whole` is the server-wide value; the second site has `other`."""
    lines = [
        whole,
        f"FileCachePath {server.cache}",
        # A purge reaches the optimizer's copies, and the HTML cache serves.
        "EnableCachePurge on",
        "DaemonHtmlCache serve-variants",
        "AgentOptimize on",
        f"LogDir {server.base}/pagespeed_log",
    ]
    (server.base / "pagespeed_log").mkdir(exist_ok=True)
    os.chmod(server.base / "pagespeed_log", 0o777)
    (server.base / "htdocs" / "a.html").write_text(HTML)
    if connected:
        lines += [
            f"DaemonSocketPath {SOCKET}",
            f"DaemonVolumePath {VOLUME}",
        ]
    base = server.base
    if isinstance(server, Nginx):
        user = f"user {server.user[0]} {server.user[1]};" if server.user else ""
        options = "\n  ".join(f"pagespeed {line};" for line in lines)
        site = "server {{ listen 127.0.0.1:{port}; server_name {name}; root {base}/htdocs; {line} }}"
        port = server.port
        server.conf.write_text(
            f"""{server.load_module}
{user}
worker_processes 1;
pid {server.pid_file};
error_log {server.log} info;
events {{ worker_connections 64; }}
http {{
  access_log off;
  types {{ text/html html; text/plain txt; }}
  client_body_temp_path {base}/body;
  proxy_temp_path {base}/proxy;
  fastcgi_temp_path {base}/fastcgi;
  uwsgi_temp_path {base}/uwsgi;
  scgi_temp_path {base}/scgi;
  {options}
  {site.format(port=port, name="on.example.com", base=base, line="")}
  {site.format(port=port, name="other.example.com", base=base, line=f"pagespeed {other};")}
}}
"""
        )
        return
    user = f"User {server.user[0]}\nGroup {server.user[1]}" if server.user else ""
    options = "\n".join(
        f"ModPagespeed {line}" if line == whole else f"ModPagespeed{line}" for line in lines
    )
    server.conf.write_text(
        f"""{server.modules}
{user}
ServerName localhost
Listen 127.0.0.1:{server.port}
PidFile {server.pid_file}
DefaultRuntimeDir {base}
ErrorLog {server.log}
LogLevel info
DocumentRoot {base}/htdocs
<Directory {base}/htdocs>
  Require all granted
</Directory>
<Files "*.html">
  ForceType text/html
  SetOutputFilter MOD_PAGESPEED_OUTPUT_FILTER
</Files>
{options}
<VirtualHost 127.0.0.1:{server.port}>
  ServerName on.example.com
  DocumentRoot {base}/htdocs
</VirtualHost>
<VirtualHost 127.0.0.1:{server.port}>
  ServerName other.example.com
  DocumentRoot {base}/htdocs
  ModPagespeed {other}
</VirtualHost>
"""
    )


def _get(server, host, path):  # noqa: F811
    connection = http.client.HTTPConnection("127.0.0.1", server.port, timeout=10)
    try:
        connection.request("GET", path, headers={"Host": host})
        response = connection.getresponse()
        return response.status, response.read().decode()
    finally:
        connection.close()


def _assert_both_answer(server, seconds=3.0):  # noqa: F811
    """Long enough for what a child process starts in the background."""
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        for host in ("on.example.com", "other.example.com"):
            for path, text in (("/a.txt", "a"), ("/a.html", "one page")):
                try:
                    status, body = _get(server, host, path)
                except (OSError, http.client.HTTPException) as error:
                    time.sleep(1)  # Until the log says how a child ended.
                    pytest.fail(
                        f"{host}{path}: {error!r}; the log: {server.log_text()[-4000:]}"
                    )
                assert (status, text in body) == (200, True), (host, path, body)
        time.sleep(0.2)
    crashes = re.findall(r".*(?:exit signal|exited on signal).*", server.log_text())
    assert not crashes, f"{len(crashes)} child processes crashed: {crashes[0]}"


# (server-wide value, the second site's value)
MODES = [
    # On nginx, off means unplugged.
    pytest.param("on", "off", id="one-site-off"),
    pytest.param("off", "off", id="whole-server-off"),
    pytest.param("on", "unplugged", id="one-site"),
    pytest.param("unplugged", "unplugged", id="whole-server"),
    pytest.param("unplugged", "on", id="all-but-one"),
]


@pytest.mark.requires_module
@pytest.mark.parametrize("mpm", ["event", "prefork"])
@pytest.mark.parametrize("connected", [False, True], ids=["alone", "optimizer"])
@pytest.mark.parametrize("whole, other", MODES)
def test_every_site_answers_after_start_and_reload(
    server, whole, other, connected, mpm  # noqa: F811
):
    if connected and not (VOLUME and os.path.exists(SOCKET)):
        pytest.skip("needs the optimizer (PAGESPEED_DAEMON_LANE)")
    if isinstance(server, Apache):
        load = f"{MODS_AVAILABLE}/mpm_{mpm}.load"
        if not os.path.exists(load):
            pytest.skip(f"Apache has no mpm_{mpm}")
        server.modules = re.sub(r"\S*/mpm_\w+\.load", load, server.modules)
        assert load in server.modules
    elif mpm != "event":
        pytest.skip("MPMs are Apache's")

    _configure(server, whole, other, connected)
    server.start()
    if connected:
        with open(f"/proc/{server.master}/maps", encoding="utf-8") as maps:
            assert "libpagespeed" in maps.read(), server.log_text()
    _assert_both_answer(server)
    server.reload()
    _assert_both_answer(server)
    assert _alive(server.master)


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
