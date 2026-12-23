# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The Apache lane's provider for the HTML cache live conformance rows.

Lane fixture "daemon_html_conformance" (setup_apache_test.sh): an optimizer
worker of its own (html_mode full, the worker's default, agent-optimize on)
and one site file this provider rewrites for every row, then reloads the
server with a graceful restart. A row's "worker" is checked against the
state that worker publishes, never applied. Each row gets:

  * www.example.test on port 443 over TLS (the host and scheme the rows'
    URLs name), with a CacheFragment of its own, so its entries are in a
    keyspace no other row has written;
  * the origin this provider runs on 127.0.0.1, behind mod_proxy, serving
    the row's status, header lines and body for every path;
  * the row's knobs as Apache directives (see _vhost).

settle() waits for a positive signal: the access log line of every request
it has received a response for. Apache writes it from the log_transaction
hook, after the handler and every output filter returned, and the HTML
cache's commit runs inline in an output filter after the response's last
brigade went out, so a logged request's store or removal has finished. A
request whose response has not arrived (a held origin) is not waited for.

`process` names a server process: Apache runs prefork here, and a connection
is served by one child for as long as it is open, so each name keeps one
connection open for the row.

A row whose origin is the adversarial origin (`{"app": "adversarial", "kind":
...}`) gets the app, started once in this process on a port of its own, behind
the row's virtual host in that kind (daemon_html_adversarial.apache_origin):
mod_proxy_http, a CGI shim, or a document root served by the default handler.
origin_requests() is what the app received, and for the static kind the
document root's request log less the requests the module answered from the
HTML cache.
"""

import hashlib
import http.client
import shutil
import tempfile
import json
import os
import re
import socket
import ssl
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler
from typing import Dict, Iterable, List, Optional, Tuple
from urllib.parse import quote, urlsplit

from pagespeed_test_framework import daemon_html_adversarial as adversarial
from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework.closing_origin import ClosingOrigin
from pagespeed_test_framework.daemon_html_conformance import (
    HeaderLines,
    ProviderUnsupported,
    Response,
    StoredEntry,
)

HOST = "www.example.test"
# What the admin console sends with a state-changing cache action.
ADMIN_HEADERS = [("X-Requested-With", "XMLHttpRequest"), ("Content-Length", "0")]
SCHEME = "https"
# The optimizer worker's default compression levels, which restart_worker
# restores after a row.
WORKER_GZIP_LEVEL = 6
WORKER_BROTLI_LEVEL = 6
PROBE_SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            "daemon_html_volume_probe.py")

# Every knob this provider turns into configuration.
KNOBS = frozenset([
    "header_add", "header_always", "header_early", "expires", "auth",
    "alias", "default_vhost", "in_place", "pagespeed_off_location",
    "agent_optimize_off_location", "ignore_client_directives",
    "compress_markdown", "third_party_filter", "poll_interval_s",
    "chained_module_origin", "front_controller",
    # Serving cached HTML.
    "serve_scope", "max_age_s", "credentialed", "ignore_cookies",
    "agent_default_max_age_s", "max_bytes", "grace_s",
    "expires_by_type", "deflate", "brotli", "ssi", "substitute", "proxy_html",
    "rewriter_off_for_type", "rewriter_declines",
    "disable_rewrite_on_no_transform", "tls_front", "respect_xfp",
    "redirect", "merge_slashes", "policy_rules", "filters",
])

# The front_controller knob: static pages under /fc/ in the docroot (index.html
# with the row's origin body, alt.html with page_v2), served by httpd itself
# with a 300 s lifetime (mod_expires), reached through the named shape:
#   vhost-rewrite      a server-level RewriteRule to a local path (/fc/page)
#   vhost-rewrite-pt   the same with [PT] (/fc/page)
#   header-keyed       X-Test-Variant: b sends /fc/page to alt.html, any other
#                      request to index.html ([NV], server level)
#   pathinfo-keyed     X-Test-Variant: b sends /fc/pi to index.html/b, any
#                      other request to index.html/a (only the path info
#                      differs)
#   fallbackresource   FallbackResource /fc/index.html for /fc/
#   directoryindex     DirectoryIndex index.html for /fc/
#
# The shapes below put the front controller's scripts in /fc/ instead
# (index.php, alt.php, bot.php and local.php, CGI programs that forward to
# the adversarial origin's /fc/<name>.php, which the row's origin must be),
# reached from a client URL such as /fc/blog/post/ through one internal
# redirect:
#   htaccess-wordpress  the stock WordPress .htaccess (RewriteBase /fc/),
#                       with its Authorization line
#   htaccess-short      /fc/short/ rewritten to /fc/short.php (fresh 9 s)
#   directory-rewrite   the same rules in <Directory> (no .htaccess)
#   htaccess-keyed-cookie, htaccess-keyed-ua, htaccess-keyed-header
#                       requests with a _ga cookie, a GPTBot User-Agent or
#                       X-Test-Variant: b go to alt.php, the rest to
#                       index.php ([NV] on the condition)
#   htaccess-keyed-header-vary
#                       the header rule without [NV]: mod_rewrite adds
#                       Vary: X-Test-Variant to the branch that matched
#   two-hop             /fc/hop1 rewrites to /fc/sub/hop2, which rewrites to
#                       /fc/index.php (two internal redirects)
#   error-document      ErrorDocument 404 /fc/index.php for /fc/ (a missing
#                       file is answered by the script with 200)
#   cgi-local-redirect  /fc/local.php answers with a local Location:
#                       /fc/index.php, which mod_cgi turns into an internal
#                       redirect
#   htaccess-keyed-address
#                       requests from 192.0.2.7 go to alt.php, the rest to
#                       index.php (mod_remoteip takes the address from
#                       X-Forwarded-For sent by 127.0.0.1)
#   htaccess-pathinfo-keyed
#                       X-Test-Variant: b sends /fc/pi/ to index.php/b, any
#                       other request to index.php/a ([NV]; only the path
#                       info differs)
#   htaccess-residual-env
#                       /fc/page/ always runs index.php; X-Test-Variant: b
#                       sets FC_SCRIPT (SetEnvIf), and the script then asks
#                       the origin for /fc/alt.php instead
#   htaccess-ssi        /fc/ssi/ runs ssi.php, whose output includes
#                       ssi-fragment.txt (mod_include, Options +Includes)
#   htaccess-plain      /fc/plain/ rewritten to /fc/plain.php, which sends
#                       no Cache-Control line (mod_expires, when the row
#                       loads it, gives the lifetime)
#   htaccess-action     /fc/act/ rewritten to /fc/page.act, which an Action
#                       handler sends on to /fc/index.php (two internal
#                       redirects)
FRONT_CONTROLLER_HOP_SHAPES = frozenset([
    "htaccess-wordpress", "htaccess-short", "directory-rewrite", "htaccess-keyed-cookie",
    "htaccess-keyed-ua", "htaccess-keyed-header", "htaccess-keyed-header-vary",
    "two-hop", "error-document", "cgi-local-redirect", "htaccess-keyed-address",
    "htaccess-pathinfo-keyed", "htaccess-residual-env", "htaccess-ssi",
    "htaccess-action", "htaccess-plain",
])
FRONT_CONTROLLER_SHAPES = frozenset([
    "vhost-rewrite", "vhost-rewrite-pt", "header-keyed", "pathinfo-keyed",
    "fallbackresource", "directoryindex",
]) | FRONT_CONTROLLER_HOP_SHAPES
# The stock WordPress rules, for a blog installed in /fc/.
WORDPRESS_HTACCESS = """# BEGIN WordPress
RewriteEngine On
RewriteRule .* - [E=HTTP_AUTHORIZATION:%{HTTP:Authorization}]
RewriteBase /fc/
RewriteRule ^index\\.php$ - [L]
RewriteCond %{REQUEST_FILENAME} !-f
RewriteCond %{REQUEST_FILENAME} !-d
RewriteRule . /fc/index.php [L]
# END WordPress
"""
# The text the htaccess-ssi shape's include brings in: an SSI directive
# itself, which mod_include does not parse in an included file, so a page
# parsed a second time would show the date instead.
SSI_FRAGMENT = '<p id="ssi-literal">literal:<!--#echo var="DATE_LOCAL" -->:literal</p>\n'
# The fc-client-location-user protection: a fixup that sets a user.
FC_USER_LUA = """function set_user(r)
    r.user = "fc-user"
    return apache2.DECLINED
end
"""
# The rule of each keyed shape: the condition that sends a request to
# alt.php.
KEYED_CONDITIONS = {
    "htaccess-keyed-cookie": 'RewriteCond %{HTTP_COOKIE} (^|;\\s*)_ga= [NV]',
    "htaccess-keyed-ua": 'RewriteCond %{HTTP_USER_AGENT} GPTBot [NV]',
    "htaccess-keyed-header": 'RewriteCond %{HTTP:X-Test-Variant} =b [NV]',
    "htaccess-keyed-header-vary": 'RewriteCond %{HTTP:X-Test-Variant} =b',
    "htaccess-keyed-address": 'RewriteCond %{REMOTE_ADDR} =192.0.2.7',
}
# The one line the lane's pagespeed.conf adds the rewriter with.
REWRITER_BY_TYPE = "AddOutputFilterByType MOD_PAGESPEED_OUTPUT_FILTER text/html"
# The paths of the adversarial origin the access-control variants protect.
PROTECTED_PATHS = ("/fresh",)


def _env(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        raise ProviderUnsupported(f"{name} is not set (lane fixture daemon_html_conformance)")
    return value


def _proc_stat(pid: str) -> Optional[List[str]]:
    """The fields of /proc/<pid>/stat after the command name, so [0] is the
    state (field 3), [1] the parent pid (field 4), [19] the start time
    (field 22); None when there is no such process."""
    try:
        with open(f"/proc/{pid}/stat") as f:
            fields = f.read().rsplit(")", 1)[1].split()
    except (OSError, IndexError):
        return None
    return fields if len(fields) > 19 else None


def _proc_comm(pid: str) -> str:
    try:
        with open(f"/proc/{pid}/comm") as f:
            return f.read().strip()
    except OSError:
        return ""


SERVER_COMMS = ("apache2", "httpd")


def _server_parent(pid: str):
    """(pid, start time) when `pid` is a live httpd parent: an httpd process
    whose own parent is not httpd. Otherwise why not, as a string."""
    comm = _proc_comm(pid)
    st = _proc_stat(pid)
    if st is None or comm not in SERVER_COMMS:
        return f"{comm or 'no such process'}, not an httpd process"
    if st[0] == "Z":
        return "an exited process"
    if _proc_comm(st[1]) in SERVER_COMMS:
        return f"a child of httpd process {st[1]}, not the parent"
    return (pid, st[19])


class _Origin:
    """The row's origin: one status, header set and body for every path.
    Records the header lines of every request it receives."""

    def __init__(self, port: int) -> None:
        self.lock = threading.Lock()
        self.status = 200
        self.headers: HeaderLines = []
        self.body = b""
        self.echo = False
        self.truncate = False
        self.seen: List[HeaderLines] = []
        # path -> (content type, body): what a page refers to. Requests for
        # these are not recorded.
        self.files: Dict[str, Tuple[str, bytes]] = {}
        # hold_origin: the next response waits for `release` after its
        # headers.
        self.hold_next = False
        self.release = threading.Event()
        # (method, path) of each response held now (headers out, body
        # waiting for release).
        self.holding: List[Tuple[str, str]] = []
        origin = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):  # quiet
                pass

            def _answer(self, head: bool) -> None:
                lines = [(n, v) for n, v in self.headers.items()]
                with origin.lock:
                    file = origin.files.get(self.path)
                    if file is not None:
                        status, body = 200, file[1]
                        headers = [("Content-Type", file[0]), ("Cache-Control", "max-age=300")]
                        hold = None
                    else:
                        origin.seen.append(lines)
                        status, headers, body = origin.status, list(origin.headers), origin.body
                        hold = origin.release if origin.hold_next else None
                        origin.hold_next = False
                self.send_response(status)
                for n, v in headers:
                    self.send_header(n, v)
                truncate = origin.truncate
                # A truncated body: the length promises more than is sent,
                # and the connection is closed (an origin that broke off).
                self.send_header("Content-Length",
                                 str(len(body) + (1024 if truncate else 0)))
                self.end_headers()
                if hold is not None:
                    self.wfile.flush()
                    held = (self.command, self.path)
                    with origin.lock:
                        origin.holding.append(held)
                    try:
                        hold.wait(timeout=60)
                    finally:
                        with origin.lock:
                            if held in origin.holding:
                                origin.holding.remove(held)
                if not head:
                    self.wfile.write(body)
                if truncate:
                    self.wfile.flush()
                    self.close_connection = True
                    self.connection.shutdown(socket.SHUT_RDWR)

            def do_GET(self):  # noqa: N802
                self._answer(False)

            def do_HEAD(self):  # noqa: N802
                self._answer(True)

        self.server = ClosingOrigin(("127.0.0.1", port), Handler)
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def configure(self, status: int, headers: HeaderLines, body: bytes, echo: bool,
                  truncate: bool = False) -> None:
        with self.lock:
            self.status, self.headers, self.body, self.echo = status, headers, body, echo
            self.truncate = truncate
            self.seen = []
            self.files = {}
            self.hold_next = False
            self.release.set()
            self.release = threading.Event()

    def close(self) -> None:
        self.server.shutdown()
        self.server.server_close()


# The parent's line after it reread the configuration on a (re)start, by MPM:
# prefork AH00163, worker AH00292, event AH00489.
RESUMED_LINE = re.compile(r"AH00(?:163|292|489).*resuming normal operations")
# The parent's line before it exits on a configuration that does not load:
# AH00013-AH00016 at the first start, AH00017-AH00020 ("..., exiting") on a
# restart (AH00020 "Configuration Failed, exiting"). The code starts the
# message: after the "[...] " fields, or at the start of the line (startup
# messages have no fields), never inside a URL or a quoted message.
CONFIG_FAILED_LINE = re.compile(r"^(?:\[[^\]]*\] )*AH000(?:1[3-9]|20): ")


class ApacheProvider(conf.Provider):
    port = "apache"
    # After SIGUSR1 the parent rereads the whole configuration (starting
    # every cache), then logs "... resuming normal operations" (AH00163 under
    # prefork) and starts the new generation's children. The load gets a cap
    # of its own; the probe budget starts at that line and covers only the
    # new generation taking over. The new generation normally answers in well
    # under a second: the probe budget is sized to ride out a stall of the
    # whole host, not to detect a slow reload. One reload waits at most 170 s
    # (the load cap plus the probe budget) and a failing one reports its own
    # error within that, under the 300 s row ceiling (ROW_TIMEOUT_S in
    # test/system/system/test_daemon_html_conformance.py). A row may reload
    # twice: two reloads that each use their whole budget come to 340 s, so
    # in that worst case (the first succeeding only at the end of its budget,
    # the second failing) pytest-timeout stops the row before the second
    # reports.
    config_load_cap_s = 50.0
    probe_budget_s = 120.0
    # The highest generation any provider of this process has loaded.
    last_generation = 0

    def __init__(self, server_config) -> None:
        self.server_config = server_config
        self.state_dir = _env("PAGESPEED_DHC_DIR")
        self.site_conf = _env("PAGESPEED_DHC_SITE_CONF")
        self.volume = _env("PAGESPEED_DHC_VOLUME")
        self.socket_path = _env("PAGESPEED_DHC_SOCKET")
        self.library = os.environ.get("PAGESPEED_DHC_LIBRARY", "/usr/local/lib/libpagespeed.so")
        self.origin_port = int(_env("PAGESPEED_DHC_ORIGIN_PORT"))
        self.tls_port = int(os.environ.get("PAGESPEED_DHC_TLS_PORT", "443"))
        self.inner_port = int(_env("PAGESPEED_DHC_INNER_PORT"))
        self.cert = _env("PAGESPEED_DHC_TLS_CERT")
        self.key = _env("PAGESPEED_DHC_TLS_KEY")
        self.ctl = os.environ.get("PAGESPEED_APACHE_CTL", "apache2ctl")
        self.worker_user = os.environ.get("PAGESPEED_DHC_WORKER_USER", "www-data")
        self.access_log = os.path.join(self.state_dir, "log", "access.log")
        self.origin: Optional[_Origin] = None
        # Goes on where an earlier provider of this process stopped: its last
        # generation must not answer for this provider's first.
        self.generation = ApacheProvider.last_generation
        self.row_index = 0
        self.live: dict = {}
        self.mode = "off"
        self.fragment = ""
        self.answered: Dict[int, int] = {}
        # The status, method and path of the last answer counted per port.
        self.answered_what: Dict[int, str] = {}
        self.answered_lock = threading.Lock()
        self.process_ports: Dict[str, set] = {}
        self.purge_ports: set = set()
        self.last_port = 0
        self.log_offset = 0
        self.connections: Dict[str, http.client.HTTPSConnection] = {}
        self.settle_timeout_s = 30.0
        # The server's PidFile (read once), and the site file shapes whose
        # configuration test passed (_graceful).
        self.pid_file: Optional[str] = None
        # (pid, start time) of the server parent the first reload signalled.
        self.parent_identity: Optional[Tuple[str, str]] = None
        self.tested_shapes: set = set()
        # Per path: whether the row's last request for it asked for Markdown.
        self.last_accept: Dict[str, bool] = {}
        # The worker's compression levels when a row changed them
        # (restart_worker); None while they are the defaults.
        self.worker_levels: Optional[Tuple[int, int]] = None
        # The adversarial origin (started at the first row that names it),
        # the row's origin kind and the directory its files go in.
        self.app: Optional[adversarial.AdversarialOrigin] = None
        self.kind: Optional[str] = None
        self.kind_origin: Optional[adversarial.ApacheOrigin] = None
        self.work_dir: Optional[str] = None
        # The plain-HTTP listener of the tls_front knob (the lane's own port).
        self.http_port = int(getattr(server_config, "port", 80) or 80)
        # The access-control variant the row put in front of its pages.
        self.protected: Optional[str] = None
        # The error log and where the row's window of it starts.
        self.error_log = os.environ.get("PAGESPEED_DHC_ERROR_LOG",
                                        "/var/log/apache2/error.log")
        self.error_log_offset = 0
        # The circuit breaker's planted-line test equipment
        # (kDaemonHtmlPlantedForbiddenLineEnv in httpd's environment).
        self.planted_file = os.environ.get("PAGESPEED_DHC_PLANTED_LINE_FILE", "")

    # ---- configuration

    def _site_id(self) -> str:
        return hashlib.sha256(self.fragment.encode()).hexdigest()

    def _uses_flush_file(self) -> bool:
        return any(
            next(iter(op)) == "purge_global" and op["purge_global"].get("via") == "flush_file"
            for s in self.live.get("steps", []) for op in s.get("pre", [])
        )

    def _vhost(self, mode: str) -> str:
        live = self.live
        knobs = live.get("vhost", {})
        agent = "on" if live.get("agent_optimize") else "off"
        poll = knobs.get("poll_interval_s", 1)
        enable_purge = not self._uses_flush_file()
        backend = f"http://127.0.0.1:{self.origin_port}"
        inner = []
        if knobs.get("chained_module_origin"):
            # A server running this module in front of the origin, on this
            # same server: the row's host proxies to it.
            inner = [
                f"<VirtualHost 127.0.0.1:{self.inner_port}>",
                "  ServerName dhc-inner.example.test",
                f'  DocumentRoot "{self.state_dir}/docroot"',
                "  ModPagespeed on",
                f'  ModPagespeedFileCachePath "{self.state_dir}/filecache"',
                f"  ModPagespeedCacheFragment {self.fragment}-inner",
                "  ModPagespeedRewriteLevel CoreFilters",
                "  ModPagespeedAgentOptimize on",
                "  ModPagespeedDaemonHtmlCache serve-variants",
                f"  ModPagespeedDaemonSocketPath {self.socket_path}",
                f"  ModPagespeedDaemonVolumePath {self.volume}",
                f"  ProxyPass / {backend}/",
                "</VirtualHost>",
                "",
            ]
            backend = f"http://127.0.0.1:{self.inner_port}"
        tls_front = bool(knobs.get("tls_front"))
        v: List[str] = [
            f"Listen 127.0.0.1:{self.inner_port}" if inner else "",
            *inner,
            # Behind a TLS-terminating front the row's host is plain HTTP.
            f"<VirtualHost *:{self.http_port if tls_front else self.tls_port}>",
            f"  ServerName {HOST}",
        ]
        aliases = knobs.get("alias", [])
        for alias in [aliases] if isinstance(aliases, str) else aliases:
            v.append(f"  ServerAlias {alias}")
        if not tls_front:
            v += [
                "  SSLEngine on",
                f"  SSLCertificateFile {self.cert}",
                f"  SSLCertificateKeyFile {self.key}",
            ]
        if self.kind != "static":
            v += [
                f'  DocumentRoot "{self.state_dir}/docroot"',
                f'  <Directory "{self.state_dir}/docroot">',
                "    Require all granted",
                "  </Directory>",
            ]
        v += [
            "  DirectoryIndex /page",
            "  KeepAlive On",
            "  KeepAliveTimeout 60",
            # A named process is one kept-alive connection: no request cap
            # may close it during a row (a window step sends dozens).
            "  MaxKeepAliveRequests 0",
            # The client port, then (last) the pid of the child that
            # answered: settle() counts lines per port, process_ids() maps
            # ports to children.
            f'  CustomLog "{self.access_log}" "%{{remote}}p %>s %m %U %P"',
            # The generation probe: answered by mod_alias, never proxied.
            f"  Redirect 410 /__dhc_generation_{self.generation}",
            '  ProxyPassMatch "^/__dhc_generation_" !',
            "  ProxyPass /pagespeed_admin !",
            "  ProxyPass /pagespeed_global_admin !",
            "  ProxyPass /mod_pagespeed_statistics !",
        ]
        shape = knobs.get("front_controller")
        if shape:
            v += self._front_controller(shape)
        v += ["  " + line for line in self._redirect_lines(knobs.get("redirect"))]
        if self.kind_origin is not None:
            v += ["  " + line for line in self.kind_origin.directives]
        else:
            v.append("  ProxyPassMatch ^/(.+)$ " + backend + "/$1")
        if inner:
            v += ["  ProxyPreserveHost On", "  RequestHeader set Host dhc-inner.example.test"]
        v += [
            "  ModPagespeed on",
            f'  ModPagespeedFileCachePath "{self.state_dir}/filecache"',
            f"  ModPagespeedCacheFragment {self.fragment}",
            "  ModPagespeedRewriteLevel "
            + ("PassThrough" if knobs.get("rewriter_declines") else "CoreFilters"),
            f"  ModPagespeedAgentOptimize {agent}",
            f"  ModPagespeedDaemonHtmlCache {mode}",
            f"  ModPagespeedDaemonSocketPath {self.socket_path}",
            f"  ModPagespeedDaemonVolumePath {self.volume}",
            f'  ModPagespeedLogDir "{self.state_dir}/log"',
            f"  ModPagespeedCacheFlushPollIntervalSec {int(poll)}",
            f"  ModPagespeedEnableCachePurge {'on' if enable_purge else 'off'}",
            "  ModPagespeedPurgeMethod PURGE",
            "  <Location /pagespeed_admin>",
            "    SetHandler pagespeed_admin",
            "  </Location>",
            "  <Location /pagespeed_global_admin>",
            "    SetHandler pagespeed_global_admin",
            "  </Location>",
        ]
        in_place = knobs.get("in_place", {})
        v.append("  ModPagespeedInPlaceResourceOptimization "
                 + ("off" if in_place.get("enabled") is False else "on"))
        if "s_maxage" in in_place:
            v.append(f"  ModPagespeedInPlaceSMaxAgeSec {int(in_place['s_maxage'])}")
        if knobs.get("expires"):
            seconds = {"1h": 3600}.get(knobs["expires"])
            if seconds is None:
                raise ProviderUnsupported(f"expires {knobs['expires']!r}")
            v += ["  ExpiresActive On", f'  ExpiresDefault "access plus {seconds} seconds"']
        for name, value in knobs.get("header_add", []):
            verb = "append" if name.lower() == "vary" else (
                "set" if name.lower() == "cache-control" else "add")
            v.append(f'  Header {verb} {name} "{value}"')
        for name, value in knobs.get("header_always", []):
            v.append(f'  Header always set {name} "{value}"')
        for name, value in knobs.get("header_early", []):
            # httpd's early form: applied before the handler runs.
            v.append(f'  Header set {name} "{value}" early')
        auth = knobs.get("auth")
        if isinstance(auth, str):
            # The adversarial origin's /auth page behind `Require <auth>`.
            auth = {"location": "/auth", "user": "u", "password": "p", "require": auth}
        if auth:
            if auth.get("user") != "u" or auth.get("password") != "p":
                raise ProviderUnsupported("auth: the lane's password file holds u:p only")
            v += [
                f'  <Location {auth["location"]}>',
                "    AuthType Basic",
                "    AuthName conformance",
                f'    AuthUserFile "{self.state_dir}/htpasswd"',
                f'    Require {auth["require"]}',
                "  </Location>",
            ]
        off = knobs.get("pagespeed_off_location")
        if off:
            v += [f"  <Location {off}>", "    ModPagespeed off", "  </Location>"]
        agent_off = knobs.get("agent_optimize_off_location")
        if agent_off:
            # PassThrough there too: the vhost's CoreFilters image rewriting
            # names Accept in the HTML Vary on its own, which would hide
            # whether the location still advertises Accept for Markdown.
            v += [f"  <Location {agent_off}>",
                  "    ModPagespeedAgentOptimize off",
                  "    ModPagespeedRewriteLevel PassThrough", "  </Location>"]
        ignore = knobs.get("ignore_client_directives")
        if ignore:
            path, value = ignore["location"]
            v += [f"  ModPagespeedIgnoreClientDirectives {ignore['server']}",
                  f"  <Location {path}>",
                  f"    ModPagespeedIgnoreClientDirectives {value}", "  </Location>"]
        compress = knobs.get("compress_markdown")
        if compress:
            if isinstance(compress, dict) and compress.get("ignores_no_compress"):
                # A filter that marks every response it sees encoded, never
                # looking at no-gzip.
                v += [
                    f'  LuaOutputFilter dhc_mark_encoded "{self.state_dir}/lua/filters.lua" mark_encoded',
                    "  AddOutputFilterByType dhc_mark_encoded text/markdown",
                ]
            else:
                v.append("  AddOutputFilterByType DEFLATE text/markdown text/html")
        third = knobs.get("third_party_filter")
        if third:
            if "adds" in third:
                if third["adds"] != [["X-Filter", "1"]]:
                    raise ProviderUnsupported(f"third_party_filter adds {third['adds']!r}")
                v += [
                    f'  LuaOutputFilter dhc_add_header "{self.state_dir}/lua/filters.lua" add_header',
                    "  AddOutputFilterByType dhc_add_header text/markdown text/html",
                ]
            if "rewrites_body" in third:
                v += [
                    f"  AddOutputFilterByType SUBSTITUTE {third['rewrites_body']}",
                    '  Substitute "s/e/EE/"',
                ]
        v += ["  " + line for line in self._serve_knob_lines(knobs)]
        v += ["</VirtualHost>", ""]
        return "\n".join(v)

    def _front_controller(self, shape: str) -> List[str]:
        if shape not in FRONT_CONTROLLER_SHAPES:
            raise ProviderUnsupported(f"front_controller {shape!r}")
        root = f"{self.state_dir}/docroot"
        if shape in FRONT_CONTROLLER_HOP_SHAPES:
            return self._front_controller_hop(shape, root)
        out = [
            '  ProxyPassMatch "^/fc(/|$)" !',
            f'  <Directory "{root}/fc">',
            "    Require all granted",
            # mod_expires, which runs ahead of the store snapshot (a Header
            # line would run after it, and the page would have no lifetime).
            "    ExpiresActive On",
            '    ExpiresDefault "access plus 300 seconds"',
            "    AcceptPathInfo On",
        ]
        if shape == "fallbackresource":
            out.append("    FallbackResource /fc/index.html")
        if shape == "directoryindex":
            out.append("    DirectoryIndex index.html")
        out.append("  </Directory>")
        if shape == "vhost-rewrite":
            out += ["  RewriteEngine On",
                    f'  RewriteRule "^/fc/page$" "{root}/fc/index.html" [L]']
        elif shape == "vhost-rewrite-pt":
            out += ["  RewriteEngine On",
                    '  RewriteRule "^/fc/page$" "/fc/index.html" [PT,L]']
        elif shape == "header-keyed":
            out += ["  RewriteEngine On",
                    '  RewriteCond "%{HTTP:X-Test-Variant}" "=b" [NV]',
                    f'  RewriteRule "^/fc/page$" "{root}/fc/alt.html" [L]',
                    f'  RewriteRule "^/fc/page$" "{root}/fc/index.html" [L]']
        elif shape == "pathinfo-keyed":
            out += ["  RewriteEngine On",
                    '  RewriteCond "%{HTTP:X-Test-Variant}" "=b" [NV]',
                    f'  RewriteRule "^/fc/pi$" "{root}/fc/index.html/b" [L]',
                    f'  RewriteRule "^/fc/pi$" "{root}/fc/index.html/a" [L]']
        return out

    def _front_controller_hop(self, shape: str, root: str) -> List[str]:
        out = [
            '  ProxyPassMatch "^/fc(/|$)" !',
            f'  <Directory "{root}/fc">',
            "    Require all granted",
            "    Options +ExecCGI",
            "    CGIPassAuth On",
            "    AddHandler cgi-script .php",
            "    AllowOverride FileInfo",
        ]
        if shape == "htaccess-residual-env":
            out.append('    SetEnvIf X-Test-Variant "^b$" FC_SCRIPT=/fc/alt.php')
        if shape == "htaccess-ssi":
            out.append("    Options +Includes")
        if shape == "htaccess-action":
            out += ["    AddHandler fc-action .act",
                    "    Action fc-action /fc/index.php virtual"]
        if shape == "directory-rewrite":
            out += ["    RewriteEngine On",
                    "    RewriteBase /fc/",
                    r"    RewriteRule ^index\.php$ - [L]",
                    "    RewriteCond %{REQUEST_FILENAME} !-f",
                    "    RewriteCond %{REQUEST_FILENAME} !-d",
                    "    RewriteRule . /fc/index.php [L]"]
        out.append("  </Directory>")
        if shape == "error-document":
            out.append("  ErrorDocument 404 /fc/index.php")
        if shape == "htaccess-keyed-address":
            out += ["  RemoteIPHeader X-Forwarded-For",
                    "  RemoteIPInternalProxy 127.0.0.1"]
        return out

    def _write_front_controller_hop(self, shape: str, root: str) -> None:
        if self.app is None:
            raise ProviderUnsupported(
                f"front_controller {shape!r} needs the adversarial origin")
        work = os.path.join(self._work_dir(), "fc")
        os.makedirs(work, exist_ok=True)
        for name in ("index", "alt", "bot", "local", "short", "ssi", "plain"):
            path = adversarial.write_fc_cgi_shim(
                os.path.join(work, f"{name}.php"), "127.0.0.1", self.app.port)
            subprocess.run(["sudo", "install", "-m", "0755", path,
                            f"{root}/{name}.php"], check=True)
        htaccess = ""
        if shape == "htaccess-wordpress":
            htaccess = WORDPRESS_HTACCESS
        elif shape == "htaccess-short":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^short/$ /fc/short.php [L]\n")
        elif shape in KEYED_CONDITIONS:
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^(index|alt|bot|local)\\.php$ - [L]\n"
                        f"{KEYED_CONDITIONS[shape]}\n"
                        "RewriteRule ^page/$ /fc/alt.php [L]\n"
                        "RewriteRule ^page/$ /fc/index.php [L]\n")
        elif shape == "htaccess-pathinfo-keyed":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^(index|alt|bot|local)\\.php(/|$) - [L]\n"
                        "RewriteCond %{HTTP:X-Test-Variant} =b [NV]\n"
                        "RewriteRule ^pi/$ /fc/index.php/b [L]\n"
                        "RewriteRule ^pi/$ /fc/index.php/a [L]\n")
        elif shape == "htaccess-residual-env":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^page/$ /fc/index.php [L]\n")
        elif shape == "htaccess-ssi":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^ssi/$ /fc/ssi.php [L]\n")
            self._sudo_write(f"{root}/ssi-fragment.txt", SSI_FRAGMENT)
        elif shape == "htaccess-plain":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^plain/$ /fc/plain.php [L]\n")
        elif shape == "htaccess-action":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^act/$ /fc/page.act [L]\n")
        elif shape == "two-hop":
            htaccess = ("RewriteEngine On\nRewriteBase /fc/\n"
                        "RewriteRule ^hop1$ /fc/sub/hop2 [L]\n")
            subprocess.run(["sudo", "mkdir", "-p", f"{root}/sub"], check=True)
            self._sudo_write(f"{root}/sub/.htaccess",
                             "RewriteEngine On\nRewriteBase /fc/sub/\n"
                             "RewriteRule ^hop2$ /fc/index.php [L]\n")
        if htaccess:
            self._sudo_write(f"{root}/.htaccess", htaccess)

    def _write_front_controller_pages(self, bodies: Dict[str, str]) -> None:
        root = f"{self.state_dir}/docroot/fc"
        # Each row starts from an empty directory: no page, script or
        # .htaccess of an earlier row stays behind.
        subprocess.run(["sudo", "rm", "-rf", root], check=True)
        subprocess.run(["sudo", "mkdir", "-p", root], check=True)
        shape = self.live["vhost"]["front_controller"]
        if shape in FRONT_CONTROLLER_HOP_SHAPES:
            self._write_front_controller_hop(shape, root)
            return
        origin = self.live["origin"]
        self._sudo_write(f"{root}/index.html", bodies[origin["body_ref"]])
        self._sudo_write(f"{root}/alt.html", bodies["page_v2"])
    def _redirect_lines(self, redirect: Optional[str]) -> List[str]:
        """POST /item answered with a redirect to /fresh by the server
        itself (the redirect knob), before any origin kind sees it."""
        if not redirect:
            return []
        target = f"{SCHEME}://{HOST}/fresh"
        out = ['ProxyPass "/item" "!"']
        if redirect == "cgi-location":
            # A CGI Location: with no Status, which mod_cgi answers 302.
            path = os.path.join(self._work_dir(), "redirect", "item.cgi")
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as f:
                f.write("#!/bin/sh\ncat > /dev/null\n"
                        f"printf 'Location: {target}\\r\\n\\r\\n'\n")
            os.chmod(path, 0o755)
            out += [f'ScriptAlias "/item" "{path}"',
                    f'<Directory "{os.path.dirname(path)}">',
                    "  Options +ExecCGI", "  Require all granted", "</Directory>"]
        elif redirect == "alias-redirect":
            out.append(f"Redirect 303 /item {target}")
        elif redirect == "rewrite-redirect":
            out += ["RewriteEngine On", f"RewriteRule ^/item$ {target} [R=303,L]"]
        else:
            raise ProviderUnsupported(f"redirect {redirect!r}")
        return out

    def _serve_knob_lines(self, knobs: dict) -> List[str]:
        """The serving-cached-HTML knobs as directives of the row's host."""
        out: List[str] = []
        if "filters" in knobs:
            out.append(f"ModPagespeedEnableFilters {','.join(knobs['filters'])}")
            # The host has no address; what the page refers to comes from the origin.
            out.append(f'ModPagespeedMapOriginDomain "http://127.0.0.1:{self.origin_port}" '
                       f'"https://{HOST}"')
        for line in knobs.get("policy_rules", []):
            out.append(f"ModPagespeedDaemonHtmlCachePolicy {line}")
        if "serve_scope" in knobs:
            out.append(f"ModPagespeedDaemonHtmlCacheServeScope {knobs['serve_scope']}")
        if "max_age_s" in knobs:
            out.append(f"ModPagespeedDaemonHtmlCacheMaxAge {int(knobs['max_age_s'])}")
        if "grace_s" in knobs:
            out.append(f"ModPagespeedDaemonHtmlCacheGrace {int(knobs['grace_s'])}")
        if "agent_default_max_age_s" in knobs:
            out.append("ModPagespeedDaemonHtmlCacheAgentDefaultMaxAge "
                       f"{int(knobs['agent_default_max_age_s'])}")
        if "max_bytes" in knobs:
            out.append(f"ModPagespeedDaemonHtmlMaxBytes {int(knobs['max_bytes'])}")
        if "credentialed" in knobs:
            out.append(f"ModPagespeedDaemonHtmlCacheCredentialed {knobs['credentialed']}")
        if "ignore_cookies" in knobs:
            out.append("ModPagespeedDaemonHtmlCacheIgnoreCookies "
                       + ("on" if knobs["ignore_cookies"] else "off"))
        if "respect_xfp" in knobs:
            out.append("ModPagespeedRespectXForwardedProto "
                       + ("on" if knobs["respect_xfp"] else "off"))
        if knobs.get("disable_rewrite_on_no_transform") is False:
            out.append("ModPagespeedDisableRewriteOnNoTransform off")
        if knobs.get("rewriter_declines"):
            # Pass-through HTML: the rewriter changes nothing, the origin's
            # validators stay on a miss.
            out.append("ModPagespeedModifyCachingHeaders off")
        if knobs.get("merge_slashes") is False:
            out.append("MergeSlashes Off")
        if "expires_by_type" in knobs:
            out += ["ExpiresActive On", f"ExpiresByType {knobs['expires_by_type']}"]
        if knobs.get("deflate"):
            out.append("AddOutputFilterByType DEFLATE text/html")
        if knobs.get("brotli"):
            out.append("AddOutputFilterByType BROTLI_COMPRESS text/html")
        ssi = knobs.get("ssi")
        if ssi:
            includes = "AddOutputFilterByType INCLUDES text/html"
            # The lane's server-wide AddOutputFilter INCLUDES .shtml would
            # parse the page a second time; each variant names its own.
            out += ["AddType text/html .shtml", "RemoveOutputFilter .shtml"]
            if ssi == "by_type_before":
                out += ["FilterChain !", includes, REWRITER_BY_TYPE]
            elif ssi == "by_type_after":
                out += ["FilterChain !", REWRITER_BY_TYPE, includes]
            elif ssi == "set_output_filter":
                out += ['<FilesMatch "\\.shtml$">', "  SetOutputFilter INCLUDES", "</FilesMatch>"]
            else:
                raise ProviderUnsupported(f"ssi {ssi!r}")
        if knobs.get("substitute"):
            out += ["AddOutputFilterByType SUBSTITUTE text/html",
                    f'Substitute "{knobs["substitute"]}"']
        if knobs.get("proxy_html"):
            # Rewrites the origin's links to its own address: none in the
            # app's pages, so it changes nothing but must run once.
            out += ["ProxyHTMLEnable On",
                    f"ProxyHTMLURLMap http://127.0.0.1:{self.app.port if self.app else 0} /"]
        if knobs.get("rewriter_off_for_type"):
            # The rewriter only inside a chain an operator named: no filter
            # of the rewriter's own name is in the request's chain.
            out += ["FilterChain !",
                    "FilterDeclare dhc_operator_chain",
                    "FilterProvider dhc_operator_chain MOD_PAGESPEED_OUTPUT_FILTER "
                    "\"%{CONTENT_TYPE} =~ m#^text/html#\"",
                    "FilterChain dhc_operator_chain"]
        if self.protected:
            out += self._protect_lines(self.protected)
        return out

    def _protect_lines(self, variant: str) -> List[str]:
        out: List[str] = []
        if variant in ("fc-target-valid-user", "fc-target-ip"):
            # The script the rewrite runs, not the client's URL.
            out.append('<Files "index.php">')
            if variant == "fc-target-valid-user":
                out += ["  AuthType Basic", "  AuthName conformance",
                        f'  AuthUserFile "{self.state_dir}/htpasswd"', "  Require valid-user"]
            else:
                out.append("  Require ip 192.0.2.1")
            out.append("</Files>")
            return out
        if variant == "fc-client-location-ip":
            # The client's URL only, never the script.
            return ['<Location "/fc/blog/">', "  Require ip 192.0.2.1", "</Location>"]
        if variant == "fc-client-location-user":
            # A user set on the client's URL only (no credential header, as
            # a module that authenticates from a session would), with the
            # script open: httpd does not carry it to the redirected request.
            script = f"{self.state_dir}/lua/fc_user.lua"
            self._sudo_write(script, FC_USER_LUA)
            return ['<Location "/fc/blog/">',
                    f'  LuaHookFixups "{script}" set_user', "</Location>"]
        for path in PROTECTED_PATHS:
            out.append(f'<Location "{path}">')
            if variant == "require-valid-user":
                out += ["  AuthType Basic", "  AuthName conformance",
                        f'  AuthUserFile "{self.state_dir}/htpasswd"', "  Require valid-user"]
            elif variant == "require-ip":
                out.append("  Require ip 192.0.2.1")
            else:
                raise ProviderUnsupported(f"protect {variant!r} on Apache")
            out.append("</Location>")
        return out

    def _work_dir(self) -> str:
        if self.work_dir is None:
            self.work_dir = tempfile.mkdtemp(prefix="dhc-apache-")
            os.chmod(self.work_dir, 0o755)
        return self.work_dir

    def _write_and_reload(self, mode: str) -> None:
        self.generation += 1
        ApacheProvider.last_generation = self.generation
        text = self._vhost(mode)
        # The first virtual host on the port answers unknown names: a site
        # file that sorts first, enabled directly.
        first = os.path.join(os.path.dirname(os.path.dirname(self.site_conf)),
                             "sites-enabled", "000-dhc-default.conf")
        if self.live.get("vhost", {}).get("default_vhost"):
            path, other = first, self.site_conf
        else:
            path, other = self.site_conf, first
        self._sudo_write(path, text)
        self._sudo_write(other, "# not used by this row\n")
        # What the configuration test decides on: the site file and where it
        # goes. The row's CacheFragment and generation probe path are names
        # only, so a site file that differs from a tested one in nothing else
        # loads the same way.
        shape = (path, (text.replace(self.fragment, "\0fragment\0") if self.fragment else text)
                 .replace(f"__dhc_generation_{self.generation}", "__dhc_generation_\0"))
        self._graceful(shape)
        self.mode = mode

    def _sudo_write(self, path: str, text: str) -> None:
        subprocess.run(["sudo", "tee", path], input=text.encode(), check=True,
                       stdout=subprocess.DEVNULL)

    def _parent_pid(self) -> int:
        """The server's parent process, from its PidFile. Before anything
        signals it, the pid must be an httpd process whose own parent is not
        one (the parent, not a child), and it must be the same process
        (pid and start time) the first reload found: a stale or recycled
        pid is refused, never signalled."""
        if self.pid_file is None:
            out = subprocess.run(["sudo", self.ctl, "-t", "-D", "DUMP_RUN_CFG"],
                                 capture_output=True, text=True)
            m = re.search(r'^PidFile: "?([^"\n]+?)"?$', out.stdout, re.M)
            if m is None:
                raise AssertionError(f"no PidFile in the server's run configuration: "
                                     f"{(out.stdout + out.stderr)[-500:]}")
            self.pid_file = m.group(1)
        out = subprocess.run(["sudo", "cat", self.pid_file], capture_output=True, text=True)
        pid = out.stdout.strip()
        if out.returncode != 0 or not re.fullmatch(r"[0-9]+", pid) or int(pid) <= 1:
            raise AssertionError(f"{self.pid_file}: no server pid {pid[:40]!r} "
                                 f"({out.stderr.strip()[-200:]})")
        identity = _server_parent(pid)
        if isinstance(identity, str):
            raise AssertionError(f"{self.pid_file} names pid {pid}: {identity}; not signalled")
        if self.parent_identity is None:
            self.parent_identity = identity
        elif identity != self.parent_identity:
            raise AssertionError(
                f"{self.pid_file} names pid {identity[0]} started at {identity[1]}, not the "
                f"server parent this run reloads (pid {self.parent_identity[0]} started at "
                f"{self.parent_identity[1]}); not signalled")
        return int(pid)

    def _graceful(self, shape: Optional[tuple] = None) -> None:
        # What `apachectl graceful` does: test the configuration (a parent
        # that rereads a configuration that does not load exits), then
        # SIGUSR1 to the parent. The test reads the whole server
        # configuration, so it runs once per site file shape, not per row.
        if shape is None or shape not in self.tested_shapes:
            test = subprocess.run(["sudo", self.ctl, "-t"], capture_output=True, text=True)
            if test.returncode != 0:
                raise AssertionError(
                    f"the row's configuration does not load: {test.stderr[-1500:]}")
            if shape is not None:
                self.tested_shapes.add(shape)
        pid = self._parent_pid()
        offset = self._error_log_size()
        if offset is None:
            raise AssertionError(f"error log {self.error_log}: cannot read its size "
                                 "before the reload")
        kill = subprocess.run(["sudo", "kill", "-USR1", str(pid)], capture_output=True, text=True)
        if kill.returncode != 0:
            raise AssertionError(f"SIGUSR1 to the server parent {pid} failed: "
                                 f"{kill.stderr.strip()[-300:]}")
        self._wait_config_loaded(pid, offset)
        # Live once the probe of this generation is answered by mod_alias,
        # several times in a row (old children may still take a connection).
        # Only those answers are waited for by settle(): a child of the
        # previous generation answers from its own configuration, where the
        # row's host may sit on another listener, so its line may go to
        # another vhost's access log and never reach the row's.
        start = time.monotonic()
        deadline = start + self.probe_budget_s
        good = 0
        last_status: Optional[int] = None
        last_error: Optional[str] = None
        while time.monotonic() < deadline:
            # What the most recent probe saw, and nothing an earlier one did.
            last_status = last_error = None
            try:
                r = self._send("GET", f"/__dhc_generation_{self.generation}", HOST, [],
                               count=False)
                last_status = r.status
                if r.status == 410:
                    self._count(self.last_port, f"410 GET /__dhc_generation_{self.generation}")
                    good += 1
                else:
                    good = 0
            except OSError as e:
                last_error = repr(e)
                good = 0
            if good >= 5:
                return
            time.sleep(0.1)
        load = conf.host_load_snapshot()
        raise AssertionError(
            f"the server never answered with the row's configuration (generation "
            f"{self.generation}, after {time.monotonic() - start:.1f} s: "
            + (f"last probe failed: {last_error})" if last_error
               else f"last probe status {last_status})")
            + (f"; host load: {load}" if load else ""))

    def _error_log_size(self) -> Optional[int]:
        """The server error log's size, read with the privileges the server
        log needs (None when it cannot be read)."""
        out = subprocess.run(["sudo", "stat", "-c", "%s", self.error_log],
                             capture_output=True, text=True)
        return int(out.stdout.strip()) if out.returncode == 0 else None

    def _error_log_since(self, offset: int) -> str:
        """The server error log past offset (from its start when it is now
        shorter than offset: truncated or rotated)."""
        size = self._error_log_size()
        if size is None:
            raise AssertionError(f"error log {self.error_log}: cannot read its size "
                                 "while waiting for the reload")
        if size < offset:
            offset = 0
        out = subprocess.run(["sudo", "tail", "-c", f"+{offset + 1}", self.error_log],
                             capture_output=True)
        if out.returncode != 0:
            err = out.stderr.decode("utf-8", "replace").strip()[-200:]
            raise AssertionError(f"reading the error log {self.error_log} while waiting "
                                 f"for the reload failed: {err}")
        return out.stdout.decode("latin-1")

    def _wait_config_loaded(self, pid: int, offset: int) -> None:
        """Returns once the server error log holds a new "... configured --
        resuming normal operations" line past offset (AH00163 under prefork,
        AH00292 worker, AH00489 event): the parent has reread the
        configuration and goes on to the new generation. Fails at once when
        the parent is gone or logs that the configuration failed (AH00013 to
        AH00020, see CONFIG_FAILED_LINE), and after config_load_cap_s
        otherwise. Never signals."""
        deadline = time.monotonic() + self.config_load_cap_s
        while True:
            text = self._error_log_since(offset)
            for line in text.splitlines():
                if RESUMED_LINE.search(line):
                    return
            gone = None
            if any(CONFIG_FAILED_LINE.match(line) for line in text.splitlines()):
                gone = "logged that the configuration failed"
            elif self.parent_identity is not None:
                identity = _server_parent(str(pid))
                if identity != self.parent_identity:
                    gone = (identity if isinstance(identity, str)
                            else f"pid {pid} is now another process")
            if gone is not None:
                raise AssertionError(
                    f"the server parent exited while loading the configuration ({gone}); "
                    f"error log since the reload:\n{text[-1024:]}")
            if time.monotonic() > deadline:
                raise AssertionError(
                    "the server parent did not finish loading the configuration "
                    f"within {self.config_load_cap_s:g} s; error log since the "
                    f"reload:\n{text[-1024:]}")
            time.sleep(0.1)

    # ---- Provider

    def setup(self, row_id: str, live: dict, bodies: Dict[str, str]) -> Iterable[str]:
        self.row_index += 1
        self.live = live
        self.fragment = "dhc-" + re.sub(r"[^a-z0-9]", "-", row_id.lower())
        self.protected = None
        self.error_log_offset = self._error_log_size() or 0
        if "worker" in live:
            # The lane's conformance worker runs in one state for every row:
            # a row that names one is checked against what the worker states.
            wrong = conf.worker_state_mismatches(live["worker"], self.worker_state())
            if wrong:
                raise ProviderUnsupported("; ".join(wrong))
        origin = live["origin"]
        self.kind = None
        self.kind_origin = None
        if origin.get("app") == "adversarial":
            if self.app is None:
                # A held /slow request goes after 5 s unless released: a
                # background step is joined after the next step ran.
                self.app = adversarial.AdversarialOrigin(port=0, slow_timeout=5)
            self.app.reset()
            self.kind = origin["kind"]
            work = os.path.join(self._work_dir(), "origin")
            shutil.rmtree(work, ignore_errors=True)
            self.kind_origin = adversarial.apache_origin(
                self.kind, "127.0.0.1", self.app.port, work)
            if self.kind_origin.request_log is not None:
                # The server's own process writes it.
                os.chmod(self.kind_origin.request_log, 0o666)
            for root, dirs, _ in os.walk(work):
                for d in dirs:
                    os.chmod(os.path.join(root, d), 0o755)
            os.chmod(work, 0o755)
        else:
            if self.origin is None:
                self.origin = _Origin(self.origin_port)
            self.origin.configure(
                int(origin["status"]), [tuple(h) for h in origin["headers"]],
                bodies[origin["body_ref"]].encode("utf-8"),
                bool(origin.get("echo_conditionals")),
                bool(origin.get("truncate_body")))
        self.last_accept = {}
        if live.get("vhost", {}).get("front_controller"):
            self._write_front_controller_pages(bodies)
        self._start_window()
        # A page stored in the second in which the cache directory got its
        # table of integrity hashes, or earlier, is not used: a row whose
        # reload makes that table starts in the next second.
        makes_table = not os.path.exists(
            os.path.join(self.state_dir, "filecache", "integrity-pins.v2"))
        self._write_and_reload(live["mode"])
        if makes_table:
            time.sleep(int(time.time()) + 1.05 - time.time())
        # Every request the reload sent is logged; the row's window starts
        # after them, so each line counted later belongs to a counted
        # request.
        self.settle()
        self._start_window()
        applied = {"mode", "agent_optimize", "worker"}
        applied |= {f"origin.{k}" for k in conf.ORIGIN_KEYS}
        applied |= {f"origin.{k}" for k in conf.ADVERSARIAL_ORIGIN_KEYS}
        applied |= set(live.get("vhost", {})) & KNOBS
        return applied

    def teardown(self) -> None:
        if self.planted_file:
            subprocess.run(["sudo", "rm", "-f", self.planted_file], check=False)
        if self.app is not None:
            self.app.release_slow(sticky=True)
        if self.origin is not None:
            with self.origin.lock:
                self.origin.hold_next = False
                self.origin.release.set()
        for c in self.connections.values():
            c.close()
        self.connections = {}
        if self.worker_levels not in (None, (WORKER_GZIP_LEVEL, WORKER_BROTLI_LEVEL)):
            self.restart_worker(WORKER_GZIP_LEVEL, WORKER_BROTLI_LEVEL)
        self.worker_levels = None

    def close(self) -> None:
        if self.origin is not None:
            self.origin.close()
            self.origin = None
        if self.app is not None:
            self.app.stop()
            self.app = None

    def _start_window(self) -> None:
        with self.answered_lock:
            self.answered = {}
            self.answered_what = {}
            self.process_ports = {}
            self.purge_ports = set()
        self.log_offset = self._log_size()

    def _log_size(self) -> int:
        return self._file_size(self.access_log)

    @staticmethod
    def _file_size(path: str) -> int:
        try:
            return os.path.getsize(path)
        except OSError:
            return 0

    def _logged(self) -> Dict[int, int]:
        counts: Dict[int, int] = {}
        try:
            with open(self.access_log, "rb") as f:
                f.seek(self.log_offset)
                data = f.read().decode("latin-1")
        except OSError:
            return counts
        for line in data.splitlines():
            parts = line.split(" ")
            if (len(parts) >= 4 and parts[3].startswith("/__dhc_generation_")
                    and parts[1] != "410"):
                # A probe a previous generation answered: never counted
                # (_graceful), so its line must not count either (the
                # portless settle compares totals).
                continue
            if parts and parts[0].isdigit():
                counts[int(parts[0])] = counts.get(int(parts[0]), 0) + 1
        return counts

    def _count(self, local_port: int, what: str) -> None:
        """Counts an answered request: settle() waits for its log line."""
        with self.answered_lock:
            self.answered[local_port] = self.answered.get(local_port, 0) + 1
            self.answered_what[local_port] = what

    def settle(self) -> None:
        """Returns once the access log holds a line for every request this
        provider counted (since the row's window started): the row's, its
        purges', and the reload probes the new generation answered (a probe
        an older generation answered is not waited for)."""
        with self.answered_lock:
            want = dict(self.answered)
        deadline = time.monotonic() + self.settle_timeout_s
        # mod_remoteip (the htaccess-keyed-address shape) gives each request
        # the address X-Forwarded-For names, without a port: httpd logs its
        # remote port as 0, so only the number of finished requests is known.
        live = getattr(self, "live", None) or {}
        portless = (live.get("vhost", {}).get("front_controller")
                    == "htaccess-keyed-address")
        while True:
            got = self._logged()
            if portless and sum(got.values()) >= sum(want.values()):
                return
            if all(got.get(p, 0) >= n for p, n in want.items()):
                return
            if time.monotonic() > deadline:
                with self.answered_lock:
                    what = dict(self.answered_what)
                missing = sorted(p for p, n in want.items() if got.get(p, 0) < n)
                raise AssertionError(
                    "requests answered but never finished on the server: "
                    f"{[f'{p} ({what[p]})' if p in what else p for p in missing]}")
            time.sleep(0.02)

    def _connect(self, host: str) -> http.client.HTTPConnection:
        if self.live.get("vhost", {}).get("tls_front"):
            plain = http.client.HTTPConnection("127.0.0.1", self.http_port, timeout=60)
            plain.connect()
            return plain
        context = ssl.create_default_context()
        context.check_hostname = False
        context.verify_mode = ssl.CERT_NONE

        class Conn(http.client.HTTPSConnection):
            def connect(self):
                sock = socket.create_connection((self.host, self.port), self.timeout)
                self.sock = context.wrap_socket(sock, server_hostname=host)

        conn = Conn("127.0.0.1", self.tls_port, timeout=60)
        conn.connect()
        return conn

    def _send(self, method: str, path: str, host: str, headers: HeaderLines,
              process: Optional[str] = None, count: bool = True) -> Response:
        if process is None:
            conn = self._connect(host)
        else:
            conn = self.connections.get(process)
            if conn is None:
                conn = self.connections[process] = self._connect(host)
            elif conn.sock is None:
                # http.client would reconnect, to whichever child accepts:
                # the row would no longer talk to the process it names.
                raise AssertionError(
                    f"process {process}: the server closed the connection that pins it")
        local_port = conn.sock.getsockname()[1]
        try:
            conn.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
            conn.putheader("Host", host)
            for name, value in headers:
                conn.putheader(name, value)
            conn.endheaders()
            r = conn.getresponse()
            try:
                body = r.read()
            except http.client.IncompleteRead as e:
                # The server broke the response off (an origin that did).
                body = e.partial
            response = Response(r.status, list(r.getheaders()), body)
        finally:
            if process is None:
                conn.close()
        if count:  # Every counted request is waited for by settle().
            self._count(local_port, f"{response.status} {method} {path}")
            if process is not None:
                with self.answered_lock:
                    self.process_ports.setdefault(process, set()).add(local_port)
        self.last_port = local_port
        return response

    def request_to_close(self, method, path, host, headers) -> Response:
        self.last_accept[path] = any(
            n.lower() == "accept" and "markdown" in v.lower() for n, v in headers)
        host = host or HOST
        conn = self._connect(host)
        sock = conn.sock
        local_port = sock.getsockname()[1]
        try:
            lines = [f"{method} {path} HTTP/1.1", f"Host: {host}"]
            lines += [f"{n}: {v}" for n, v in headers]
            lines.append("Connection: close")
            sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("latin-1"))
            data = b""
            while True:
                chunk = sock.recv(65536)
                if not chunk:
                    break
                data += chunk
        finally:
            conn.close()
        head, _, body = data.partition(b"\r\n\r\n")
        head_lines = head.decode("latin-1").split("\r\n")
        status = int(head_lines[0].split(" ")[1])
        out: HeaderLines = []
        for line in head_lines[1:]:
            name, _, value = line.partition(":")
            out.append((name.strip(), value.strip()))
        self._count(local_port, f"{status} {method} {path}")
        self.last_port = local_port
        return Response(status, out, body)

    def held_requests(self) -> List[Tuple[str, str]]:
        if self.kind is not None:
            return [("GET", "/slow")] * self.app.waiting("/slow")
        with self.origin.lock:
            return list(self.origin.holding)

    def process_ids(self) -> Dict[str, set]:
        """The child pid (%P) the access log recorded for each request on a
        named process's connection and for each purge, once settle() saw
        every answered request logged."""
        self.settle()
        pids: Dict[int, set] = {}
        try:
            with open(self.access_log, "rb") as f:
                f.seek(self.log_offset)
                data = f.read().decode("latin-1")
        except OSError:
            data = ""
        for line in data.splitlines():
            parts = line.split(" ")
            if len(parts) >= 5 and parts[0].isdigit():
                pids.setdefault(int(parts[0]), set()).add(parts[-1])
        with self.answered_lock:
            named = {n: set(p) for n, p in self.process_ports.items()}
            purge_ports = set(self.purge_ports)
        out: Dict[str, set] = {}
        for name, ports in named.items():
            out[name] = set().union(*(pids.get(p, set()) for p in ports))
        purge = set().union(*(pids.get(p, set()) for p in purge_ports)) if purge_ports else set()
        if purge:
            out["purge"] = purge
        return out

    def request(self, method, path, host, headers, process=None) -> Response:
        self.last_accept[path] = any(
            n.lower() == "accept" and "markdown" in v.lower() for n, v in headers)
        return self._send(method, path, host or HOST, headers, process)

    def _probe(self, path: str, host: Optional[str], ask: bool = False) -> dict:
        h = (host or HOST).lower()
        # The volume keys an entry by its path, host name, scheme and site.
        out = subprocess.run(
            ["sudo", "-u", self.worker_user, "python3", "-I", PROBE_SCRIPT,
             "--library", self.library, "--volume", self.volume, "--url", path,
             "--hostname", h.split(":")[0], "--scheme", SCHEME, "--site", self._site_id()]
            + (["--ask-socket", self.socket_path] if ask else []),
            capture_output=True, text=True, timeout=60)
        if out.returncode != 0:
            raise AssertionError(f"volume probe failed: {out.stderr.strip()}")
        return json.loads(out.stdout)

    def worker_state(self) -> dict:
        """The conformance worker's published state (volume probe
        --worker-state), read as the web server's user reads it."""
        out = subprocess.run(
            ["sudo", "-u", self.worker_user, "python3", "-I", PROBE_SCRIPT,
             "--library", self.library, "--volume", self.volume, "--worker-state"],
            capture_output=True, text=True, timeout=60)
        if out.returncode != 0:
            raise AssertionError(f"worker state probe failed: {out.stderr.strip()}")
        return json.loads(out.stdout)

    def stored_entry(self, path, host) -> Optional[StoredEntry]:
        p = self._probe(path, host)
        if not p.get("present"):
            return None
        sidecar = [tuple(x) for x in p["sidecar"]] if "sidecar" in p else None
        return StoredEntry(lifetime_s=int(p["lifetime_s"]), sidecar=sidecar)

    def markdown_ready(self, path, host) -> bool:
        # The worker derives a page's copy once a request asks for it.  When
        # the row's last request for the path asked for Markdown, the server
        # itself asked the worker (the store of an agent request, or the
        # lost-copy notify of its fall-through) and the probe does not.
        # Otherwise the probe asks as such a request would, without sending
        # one through the server, whose counters the row reads.
        ask = not self.last_accept.get(path, False)
        return bool(self._probe(path, host, ask=ask).get("markdown_ready"))

    def parent_stale(self, path, host) -> bool:
        return bool(self._probe(path, host).get("stale"))

    def coded_ready(self, path, host, codings) -> bool:
        coded = self._probe(path, host).get("coded", {})
        return all(coded.get(c) for c in codings)

    def restart_worker(self, gzip_level: int, brotli_level: int) -> None:
        # The lane's restart script for the conformance worker: the same
        # volume, socket and mode, with these levels (it waits for the socket).
        script = _env("PAGESPEED_DHC_RESTART")
        out = subprocess.run(
            ["bash", script, "--gzip-level", str(gzip_level), "--brotli-level", str(brotli_level)],
            capture_output=True, text=True, timeout=120)
        if out.returncode != 0:
            raise ProviderUnsupported(f"the worker did not restart: {out.stderr.strip()[-400:]}")
        self.worker_levels = (gzip_level, brotli_level)
        # Every server process reads the restarted worker's state anew.
        if self.fragment:
            self._write_and_reload(self.mode)

    def counters(self) -> Dict[str, int]:
        conn = http.client.HTTPConnection(self.server_config.host, self.server_config.port, timeout=30)
        try:
            conn.request("GET", self.server_config.stats_path + "?PageSpeed=off")
            text = conn.getresponse().read().decode("utf-8", "replace")
        finally:
            conn.close()
        from pagespeed_test_framework.stats import parse_statistics
        return {k: v for k, v in parse_statistics(text).items() 
                if k.startswith(("daemon_", "integrity_"))}

    def latency_histograms(self) -> Dict[str, int]:
        # The row's virtual host's admin histograms page: the JSON the
        # console reads, which leaves out a histogram with no samples. On
        # Apache (UsePerVhostStatistics off by default, as on this lane) it
        # holds the same statistics as counters() reads.
        r = self._send("GET", "/pagespeed_admin/histograms", HOST, [])
        if r.status != 200:
            raise AssertionError(f"the admin histograms page answered {r.status}: "
                                 f"{r.body[:200]!r}")
        return {h["name"]: int(h["count"]) for h in json.loads(r.body)["histograms"]
                if h["name"].startswith("daemon_html_latency_")}

    def origin_requests(self) -> List[HeaderLines]:
        if self.kind == "static":
            # The document root's answers (its request log carries no header
            # lines), less the module's answers from the HTML cache and the
            # provider's own probes.
            return [[] for m, target in adversarial.read_static_origin_requests(
                        self.kind_origin.request_log)
                    if not target.startswith("/__dhc_")]
        if self.kind is not None:
            return self.app.requests()
        with self.origin.lock:
            return [list(x) for x in self.origin.seen]

    # ---- the adversarial origin and the serving-cached-HTML ops

    def origin_fail(self, path: str, status: int) -> None:
        if self.kind is None:
            raise ProviderUnsupported("origin_fail needs the adversarial origin")
        self.app.fail(path, status)

    def release_slow(self, sticky: bool) -> None:
        if self.kind is None:
            raise ProviderUnsupported("release_slow needs the adversarial origin")
        self.app.release_slow(sticky)

    def set_vhost(self, knobs: Dict[str, object]) -> None:
        unknown = set(knobs) - KNOBS
        if unknown:
            raise ProviderUnsupported(f"knobs {sorted(unknown)}")
        self.live = dict(self.live, vhost=dict(self.live.get("vhost", {}), **knobs))
        self._write_and_reload(self.mode)

    def protect(self, variant: str) -> None:
        self._protect_lines(variant)  # refuses a variant this port has not
        self.protected = variant
        self._write_and_reload(self.mode)

    def plant_forbidden_line(self, present: bool) -> None:
        if not self.planted_file:
            raise ProviderUnsupported("PAGESPEED_DHC_PLANTED_LINE_FILE is not set")
        if present:
            subprocess.run(["sudo", "touch", self.planted_file], check=True)
        else:
            subprocess.run(["sudo", "rm", "-f", self.planted_file], check=True)

    def _breaker(self) -> dict:
        r = self._send("GET", "/pagespeed_admin/html_cache_breaker", HOST, [])
        if r.status != 200:
            raise AssertionError(f"breaker status answered {r.status}: {r.body[:200]!r}")
        return json.loads(r.body)

    def rearm_breaker(self) -> None:
        # The trip is re-armed by name once the record holds it: the process
        # that tripped runs tripped at once but writes the record later, and
        # the others read it at their next breaker tick (conf.
        # breaker_rearm_target). The answer must say it re-armed.
        deadline = time.monotonic() + 10
        while True:
            status = self._breaker()
            rearm = conf.breaker_rearm_target(status)
            if rearm is not None:
                break
            if time.monotonic() > deadline:
                raise AssertionError(f"the breaker record never showed a trip: {status!r}")
            time.sleep(0.2)
        r = self._send("POST", "/pagespeed_admin/html_cache_breaker?rearm=" + rearm, HOST,
                       ADMIN_HEADERS)
        failure = conf.rearm_answer_failure(rearm, r.status, r.body)
        if failure is not None:
            raise AssertionError(failure)

    def write_hit_path_trip(self) -> None:
        path = f"{self.volume}.html-trip.{self._site_id()}"
        # The record of daemon_html_breaker.cc: generation 0 (no re-arm yet),
        # state 1 (hit path), counter 3 (daemon_html_hit_recorded), the trip
        # time, FNV-1a 64 over the bytes before it; written under the
        # exclusive lock on the byte at 1 << 30, as the server's processes
        # write it, by the server's user.
        script = (
            "import fcntl, os, sys, time\n"
            "body = 'pshb1 %020d %01d %02d %020d ' % (0, 1, 3, int(time.time()))\n"
            "h = 14695981039346656037\n"
            "for c in body.encode():\n"
            "    h = ((h ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF\n"
            "rec = (body + '%016x\\n' % h).encode()\n"
            "fd = os.open(sys.argv[1], os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o660)\n"
            "fcntl.lockf(fd, fcntl.LOCK_EX, 1, 1 << 30, os.SEEK_SET)\n"
            "os.pwrite(fd, rec, 0)\n"
            "os.ftruncate(fd, len(rec))\n"
            "os.fsync(fd)\n"
            "fcntl.lockf(fd, fcntl.LOCK_UN, 1, 1 << 30, os.SEEK_SET)\n")
        out = subprocess.run(["sudo", "-u", self.worker_user, "python3", "-I", "-c", script, path],
                             capture_output=True, text=True, timeout=30)
        if out.returncode != 0:
            raise AssertionError(f"the trip record was not written: {out.stderr.strip()[-400:]}")

    def decision_lines(self) -> List[str]:
        # The server's user owns the log directory.
        out = subprocess.run(
            ["sudo", "-n", "sh", "-c", 'cat "$1"/*.jsonl 2>/dev/null; true', "sh",
             f"{self.state_dir}/log/daemon-html"], capture_output=True)
        return out.stdout.decode("utf-8", "replace").splitlines()

    def log_lines(self) -> List[str]:
        out = subprocess.run(["sudo", "cat", self.error_log], capture_output=True)
        if out.returncode != 0:
            raise ProviderUnsupported(f"error log {self.error_log}: {out.stderr[-200:]!r}")
        return out.stdout[self.error_log_offset:].decode("latin-1").splitlines()

    def purge_url(self, url: str, form: str) -> None:
        if form == "PURGE":
            target = url
            if url.startswith("/"):
                target = url
            r = self._send("PURGE", target, HOST, [])
        elif form == "query":
            full = url if "://" in url else f"{SCHEME}://{HOST}{url}"
            # The console's purge: POST with X-Requested-With, the URL's path.
            target = urlsplit(full).path.lstrip("/")
            r = self._send("POST", "/pagespeed_admin/cache?purge=" + quote(target, safe=""),
                           HOST, ADMIN_HEADERS)
        else:
            raise ProviderUnsupported(f"purge form {form}")
        with self.answered_lock:
            self.purge_ports.add(self.last_port)
        if r.status != 200:
            raise AssertionError(f"purge of {url} ({form}) answered {r.status}: {r.body[:200]!r}")

    def purge_global(self, via: str) -> None:
        if via == "admin":
            r = self._send("POST", "/pagespeed_global_admin/cache?purge=*", HOST,
                           ADMIN_HEADERS)
            with self.answered_lock:
                self.purge_ports.add(self.last_port)
            if r.status != 200:
                raise AssertionError(f"global purge answered {r.status}: {r.body[:200]!r}")
        elif via == "flush_file":
            path = os.path.join(self.state_dir, "filecache", "cache.flush")
            subprocess.run(["sudo", "-u", self.worker_user, "touch", path], check=True)
        else:
            raise ProviderUnsupported(f"purge via {via}")

    def set_origin_body(self, body: str) -> None:
        with self.origin.lock:
            self.origin.body = body.encode("utf-8")

    def hold_origin(self) -> None:
        with self.origin.lock:
            self.origin.release = threading.Event()
            self.origin.hold_next = True

    def release_origin(self) -> None:
        with self.origin.lock:
            self.origin.release.set()

    def set_mode(self, mode: str) -> None:
        if mode != self.mode:
            self._write_and_reload(mode)


def make_provider(server_config) -> ApacheProvider:
    return ApacheProvider(server_config)
