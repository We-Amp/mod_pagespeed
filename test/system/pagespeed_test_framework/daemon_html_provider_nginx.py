# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The nginx lane's provider for the HTML cache conformance rows.

The provider runs servers of its own, apart from the lane's main nginx, so a
row's configuration, purges and worker state touch nothing another test
reads:

  * one optimizer worker, in html_mode full (the worker's default) with
    agent-optimize on, with its own socket and volume; a row's "worker" is
    checked against the state that worker publishes, never applied;
  * two nginx masters, "a" and "b", each with one worker process, on the
    same file cache and the same volume: a step without a `process` goes to
    "a", and the cross-process rows send "a" and "b" where they say;
  * one origin, in this process, answering every path with the row's
    status, headers and body, and logging the header lines it received;
  * the adversarial origin app (daemon_html_adversarial), in this process,
    behind proxy_pass for the rows whose origin is {"app": "adversarial",
    "kind": "proxy"};
  * two FastCGI responders (test/system/daemon_html/fastcgi_origin.py), in
    this process, one forwarding to the adversarial origin and one to the
    row's origin, behind fastcgi_pass for the front_controller rows.

Each instance has a TLS listener (the row's server, https://www.example.test),
a plain listener for the same server (a purge naming http://), a plain
listener for the module in front of which a chained row puts this one, and a
loopback listener for the generation probe and the global statistics.

Every row gets its own CacheFragment, so its keys are a site of their own on
the shared volume and nothing a previous row stored can be read for it. A
row's configuration is written and both instances reloaded in setup(); a
reload counts as done when the new generation answers the probe.

settle() waits for a positive signal: every commit the module posted has
finished (the daemon_html_commits_posted and daemon_html_commits_finished
counters of each instance agree), and so has every stored-page read
(daemon_html_serve_reads_posted and daemon_html_serve_reads_finished), except
while the provider holds those reads on purpose (hold_serve_reads). The volume is read directly through the
optimizer's client library (ctypes), never with a request, so reading it moves
no counter.

Environment (exported by run_nginx_tests.sh with the daemon_html_conformance
lane fixture):

  PAGESPEED_DHC_NGINX_BINARY  the nginx binary
  PAGESPEED_DHC_MODULE        the module (ngx_pagespeed_module.so)
  PAGESPEED_DHC_DAEMON_DIR    factory_worker and libpagespeed.so
  PAGESPEED_DHC_NGINX_SRC     the nginx source tree the binary was built from
                              (the lane's test filter module is built
                              against it)
  PAGESPEED_DHC_DIR           a scratch directory this provider owns
  PAGESPEED_DHC_PORT_BASE     the origin's port; the instances take the next
                              eight, the adversarial origin the one after,
                              the two FastCGI responders the two after that
  PAGESPEED_DHC_NGINX_PRELOAD optional: a library the nginx masters start
                              with in LD_PRELOAD (an address-sanitizer
                              runtime for a sanitized module), with
                              ASAN_OPTIONS=detect_leaks=0:abort_on_error=1
"""

import atexit
import ctypes
import fcntl
import hashlib
import http.client
import itertools
import json
import os
import shutil
import signal
import socket
import ssl
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from typing import Dict, Iterable, List, Optional, Set, Tuple
from urllib.parse import quote, urlsplit

from pagespeed_test_framework import daemon_html_adversarial as adversarial
from pagespeed_test_framework import daemon_html_conformance as conf
from pagespeed_test_framework import daemon_html_volume_probe as volume_probe
from pagespeed_test_framework.stats import parse_statistics

HeaderLines = List[Tuple[str, str]]

ROW_HOST = "www.example.test"
ADMIN_PATH = "/pagespeed_admin"
GLOBAL_ADMIN_PATH = "/pagespeed_global_admin"
GLOBAL_STATISTICS_PATH = "/pagespeed_global_statistics"
# While this file exists, every HTML cache commit of the provider's servers
# waits on its commit thread (the module reads the variable naming it).
HOLD_ENV = "PAGESPEED_TEST_HTML_COMMIT_HOLD_FILE"
POSTED = "daemon_html_commits_posted"
FINISHED = "daemon_html_commits_finished"
# The module's test seams, each active while the file the variable names
# exists: every stored-page read waits on its read thread before it reads;
# every hit also asks for a recording of the request it answered; a hit's
# header block reads as also carrying a line a hit never carries.
READ_HOLD_ENV = "PAGESPEED_TEST_HTML_SERVE_READ_HOLD_FILE"
RECORD_HITS_ENV = "PAGESPEED_TEST_HTML_RECORD_HITS_FILE"
FORBIDDEN_LINE_ENV = "PAGESPEED_TEST_HTML_FORBIDDEN_LINE_FILE"
# Every stored-page read waits this many ms on its thread (a load row's
# slow disk); set in the configuration, so a reload applies it.
READ_DELAY_ENV = "PAGESPEED_TEST_HTML_SERVE_READ_DELAY_MS"
READS_POSTED = "daemon_html_serve_reads_posted"
READS_FINISHED = "daemon_html_serve_reads_finished"
# The reads one worker holds pending before it turns the next away.
READ_QUEUE_CAPACITY = 64
ADMIN_BREAKER = "/pagespeed_admin/html_cache_breaker"
HTPASSWD_USER = ("lane", "lane-password")

SETTLE_TIMEOUT_S = 90.0
# A healthy reload serves the new generation in well under a second. A
# stall of the whole host (every process held for a minute or more on a
# loaded machine) is what the reload wait ran into; the budget now outlasts
# such a stall rather than detecting a slow reload. A reload that never
# serves the new generation still fails, and says what the last probe saw
# and how loaded the host was.
RELOAD_TIMEOUT_S = 120.0


def generation_timeout_message(name: str, generation: int, elapsed_s: float,
                               last_gen: Optional[str], accepting: Optional[int],
                               last_error: Optional[str], host_load: str) -> str:
    """The error of a reload wait that ran out: which instance and
    generation, how long it waited, what the most recent probe saw (the
    generation it answered with and how many workers accepted, or the error
    it failed with) and the host load read when it gave up. Starts "nginx
    <name> did not serve generation <n>" so log searches for that text keep
    matching."""
    if last_error:
        probe = f"last probe failed: {last_error}"
    elif last_gen is None:
        probe = "no probe sent"
    else:
        probe = f"last probe answered generation {last_gen or '(none)'}"
        if accepting is not None:
            probe += f" with {accepting} accepting worker(s)"
    msg = (f"nginx {name} did not serve generation {generation} "
           f"(after {elapsed_s:.1f} s: {probe})")
    if host_load:
        msg += f"; host load: {host_load}"
    return msg


# The C API's exact-id alternates (pagespeed/system/daemon_abi.h).
ORIGINAL_ID = 0x0C
MARKDOWN_ID = 0x7C
WITHHELD_ID = 0xCC
# nginx's own filters the provider builds as dynamic modules beside the lane
# filter, in load order, and the auth_request module (the protect op's
# auth-request variant) and the addition filter (add_after_body) where the
# lane nginx does not have them built in.
LANE_FILTERS = ("ngx_http_lane_filter_module", "ngx_http_sub_filter_module",
                "ngx_http_gunzip_filter_module", "ngx_http_auth_request_module",
                "ngx_http_addition_filter_module", "ngx_http_realip_module")
# The brotli and the gzip copy of the Markdown copy.
CODED_IDS = {"br": 0xDC, "gzip": 0xEC}
# The worker's default compression levels, which restart_worker restores
# after a row.
WORKER_GZIP_LEVEL = 6
WORKER_BROTLI_LEVEL = 6
FACTS_PRESENT = 0x1
FACTS_BINDING_LIVE = 0x200
FACTS_WITHHELD = 0x800
SIDECAR_PAIRED = 0
HASH_BYTES = 32


# The front_controller knob: the WordPress server block, its pages from the
# FastCGI responder (fastcgi_pass), in the named shape:
#   wordpress                 location / { try_files $uri $uri/
#                             /fc/index.php?$args; } and location ~ \.php$
#   wordpress-short           the same, falling back to /fc/short.php (fresh
#                             9 s)
#   wordpress-target-denied   the same, with deny all in the .php location
#   wordpress-target-auth     the same, with auth_basic in the .php location
#   client-denied             the same, with location /blog/ denying all
#   drupal                    try_files $uri /fc/index.php?q=$uri&$args
#   index                     index index.php (the /fc/ directory)
#   header-keyed              X-Test-Variant: b falls back to /fc/alt.php,
#                             any other request to /fc/index.php (a map)
#   ua-keyed                  a GPTBot User-Agent falls back to /fc/bot.php
#   residual-env              one target; X-Test-Variant: b changes the
#                             script the gateway asks for (a map into a
#                             fastcgi_param)
#   first-pass-remap          /fc/alt answered from /fc/alt.php by try_files
#                             on the first pass (no redirect)
#   second-pass-remap         the hop's /fc/index.php location answers from
#                             /fc/alt.php (try_files after the serve point)
#   recursive-error-page      error_page 404 = /fc/index.php?$args with
#                             recursive_error_pages on
#   error-page                error_page 404 =200 /fc/index.php?$args
#   named-location            try_files $uri @fc
#   two-hop-rewrite           rewrite ... last, then try_files
#   two-hop-try-files         try_files to a location with its own fallback
#   x-accel                   the origin's X-Accel-Redirect: /fc-xa/...
#   x-accel-named             the origin's X-Accel-Redirect: @fcxa
#   cookie-keyed              a _ga cookie falls back to /fc/alt.php
#   geo-keyed                 a client address in 192.0.2.0/24 (realip from
#                             X-Forwarded-For) falls back to /fc/alt.php
#   root-keyed                X-Test-Variant: b picks another document root;
#                             both fall back to /fc/index.php
#   wordpress-target-auth-request  auth_request (denying) in the .php location
#   wordpress-index           index index.php, then the WordPress try_files
#                             ($uri/ answers /fc without a redirect)
#   post-rewrite              a POST, or X-Test-Variant: b, is rewritten to
#                             /fc/index.php before the serve point
#   rewrite-break-first       rewrite ... break in the client location, then
#                             try_files
#   rewrite-break-hop         rewrite ... break in the .php location
FRONT_CONTROLLER_SHAPES = frozenset([
    "wordpress", "wordpress-short", "wordpress-target-denied", "wordpress-target-auth",
    "client-denied", "drupal", "index", "header-keyed", "ua-keyed",
    "residual-env", "first-pass-remap", "second-pass-remap",
    "recursive-error-page", "error-page", "named-location",
    "two-hop-rewrite", "two-hop-try-files", "x-accel", "x-accel-named",
    "cookie-keyed", "geo-keyed", "root-keyed", "wordpress-target-auth-request",
    "wordpress-index", "post-rewrite", "rewrite-break-first", "rewrite-break-hop",
])


class ProviderSetupError(RuntimeError):
    """The lane does not give this provider what it needs."""


def _env(name: str) -> str:
    value = os.environ.get(name, "")
    if not value:
        raise ProviderSetupError(f"{name} is not set (lane fixture daemon_html_conformance)")
    return value


def _pid_is(pid: int, needle: str) -> bool:
    try:
        with open(f"/proc/{pid}/cmdline", "rb") as f:
            return needle.encode() in f.read()
    except OSError:
        return False


# ---------------------------------------------------------------------------
# The origin


class _OriginState:
    def __init__(self) -> None:
        self.lock = threading.Lock()
        self.status = 200
        self.headers: HeaderLines = []
        self.body = b""
        self.hold_next = False
        self.release = threading.Event()
        self.held: List[threading.Event] = []
        # (method, path) of each response held now (headers out, body
        # waiting).
        self.holding: List[Tuple[str, str]] = []
        self.requests: List[HeaderLines] = []
        # path -> (content type, body): what a page refers to. Requests for
        # these are not recorded.
        self.files: Dict[str, Tuple[str, bytes]] = {}

    def reset(self, status: int, headers: HeaderLines, body: bytes) -> None:
        with self.lock:
            self.status = status
            self.headers = list(headers)
            self.body = body
            self.hold_next = False
            self.requests = []
            self.files = {}
            for e in self.held:
                e.set()
            self.held = []


class _OriginHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    state: _OriginState = _OriginState()

    def _answer(self, send_body: bool) -> None:
        st = self.state
        with st.lock:
            file = st.files.get(self.path)
            if file is not None:
                status, body = 200, file[1]
                headers = [("Content-Type", file[0]), ("Cache-Control", "max-age=300")]
            else:
                st.requests.append([(n, v) for n, v in self.headers.items()])
                status, headers, body = st.status, list(st.headers), st.body
            gate = None
            if file is None and st.hold_next:
                st.hold_next = False
                gate = threading.Event()
                st.held.append(gate)
        length = int(self.headers.get("Content-Length") or 0)
        if length:
            self.rfile.read(length)
        # A single byte range is answered as an origin that supports ranges
        # would; anything else gets the whole body.
        content_range = None
        spec = self.headers.get("Range", "")
        if status == 200 and spec.startswith("bytes=") and "," not in spec:
            first, _, last = spec[len("bytes="):].partition("-")
            if first.isdigit() and (last.isdigit() or last == "") and int(first) < len(body):
                end = min(int(last), len(body) - 1) if last else len(body) - 1
                content_range = f"bytes {first}-{end}/{len(body)}"
                body = body[int(first):end + 1]
                status = 206
        self.send_response(status)
        for name, value in headers:
            self.send_header(name, value)
        if content_range is not None:
            self.send_header("Content-Range", content_range)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.flush()
        if gate is not None:
            # The headers are out; the body waits for release_origin, so the
            # server has started the response (and its capture) before it.
            held = (self.command, self.path)
            with st.lock:
                st.holding.append(held)
            try:
                gate.wait(120)
            finally:
                with st.lock:
                    if held in st.holding:
                        st.holding.remove(held)
        if send_body:
            self.wfile.write(body)

    def do_GET(self):  # noqa: N802
        self._answer(True)

    def do_HEAD(self):  # noqa: N802
        self._answer(False)

    def do_POST(self):  # noqa: N802
        self._answer(True)

    def log_message(self, *args):  # quiet
        pass


# ---------------------------------------------------------------------------
# The volume, read through the client library


class _PsCacheConfig(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("volume_path", ctypes.c_char_p),
        ("volume_size", ctypes.c_uint64),
        ("enable_checksum", ctypes.c_int),
        ("ram_cache_size", ctypes.c_size_t),
        ("max_metadata_size", ctypes.c_size_t),
    ]


class _PsHtmlStoredFacts(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("flags", ctypes.c_uint32),
        ("stored_at", ctypes.c_uint32),
        ("age_at_store", ctypes.c_uint32),
        ("lifetime_s", ctypes.c_uint32),
        ("render_ttl_s", ctypes.c_uint32),
        ("withheld_reason", ctypes.c_int),
        ("binding_hash", ctypes.c_uint8 * HASH_BYTES),
        ("markdown_hash", ctypes.c_uint8 * HASH_BYTES),
    ]


class _PsNotifyParams(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_size_t),
        ("url", ctypes.c_char_p),
        ("hostname", ctypes.c_char_p),
        ("scheme", ctypes.c_char_p),
        ("content_type", ctypes.c_int),
        ("mask", ctypes.c_uint32),
        ("agent_request", ctypes.c_int),
        ("option_context", ctypes.c_char_p),
        ("option_context_length", ctypes.c_size_t),
        ("option_signature", ctypes.c_char_p),
        ("site", ctypes.c_char_p),
        ("notify_flags", ctypes.c_uint32),
    ]


# from_module | host_vouched | html_stored, as the module's lost-copy notify.
NOTIFY_FROM_MODULE_VOUCHED_STORED = 0x1 | 0x2 | 0x8
CONTENT_HTML = 0
FACTS_NEEDS_VALIDATION = 0x2
FACTS_VARIANT_PRESENT = 0x100
# A page whose copy is not servable yet is asked for at most this often.
ASK_INTERVAL_S = 2.0


class _Volume:
    """A read handle on the worker's volume, opened as the module opens it."""

    def __init__(self, lib_path: str, volume_path: str) -> None:
        self.lib = lib = ctypes.CDLL(lib_path)
        vp = ctypes.c_void_p
        cp = ctypes.c_char_p
        lib.ps_read_shared_config_volume_size.restype = ctypes.c_uint64
        lib.ps_read_shared_config_volume_size.argtypes = [cp]
        lib.ps_cache_open.restype = ctypes.c_int
        lib.ps_cache_open.argtypes = [vp, ctypes.POINTER(vp)]
        lib.ps_cache_close.argtypes = [vp]
        lib.ps_cache_read_alternate_site.restype = ctypes.c_int
        lib.ps_cache_read_alternate_site.argtypes = [vp, cp, cp, cp, cp, ctypes.c_uint8,
                                                     ctypes.POINTER(vp)]
        lib.ps_read_origin_max_age.restype = ctypes.c_uint32
        lib.ps_read_origin_max_age.argtypes = [vp]
        lib.ps_read_origin_html_hash.restype = ctypes.POINTER(ctypes.c_uint8)
        lib.ps_read_origin_html_hash.argtypes = [vp]
        lib.ps_read_content.restype = ctypes.c_int
        lib.ps_read_content.argtypes = [vp, ctypes.POINTER(ctypes.c_void_p),
                                        ctypes.POINTER(ctypes.c_size_t)]
        lib.ps_read_free.argtypes = [vp]
        lib.ps_headers_sidecar_read.restype = ctypes.c_int
        lib.ps_headers_sidecar_read.argtypes = [vp, cp, cp, cp, cp, ctypes.POINTER(vp)]
        lib.ps_header_block_count.restype = ctypes.c_size_t
        lib.ps_header_block_count.argtypes = [vp]
        lib.ps_header_block_get.restype = ctypes.c_int
        lib.ps_header_block_get.argtypes = [
            vp, ctypes.c_size_t, ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_size_t), ctypes.POINTER(ctypes.c_void_p),
            ctypes.POINTER(ctypes.c_size_t)]
        lib.ps_header_block_pairing.restype = ctypes.c_int
        lib.ps_header_block_pairing.argtypes = [vp, ctypes.POINTER(ctypes.c_uint8)]
        lib.ps_header_block_free.argtypes = [vp]
        lib.ps_read_cache_inserted_at.restype = ctypes.c_uint32
        lib.ps_read_cache_inserted_at.argtypes = [vp]
        lib.ps_cache_read_site_purge_epoch.restype = ctypes.c_int
        lib.ps_cache_read_site_purge_epoch.argtypes = [vp, cp, ctypes.POINTER(ctypes.c_uint64)]
        lib.ps_notify_params_init_sized.argtypes = [ctypes.POINTER(_PsNotifyParams),
                                                    ctypes.c_size_t]
        lib.ps_notify_worker_ex.restype = ctypes.c_int
        lib.ps_notify_worker_ex.argtypes = [cp, ctypes.POINTER(_PsNotifyParams)]
        self.ask_socket: Optional[str] = None
        self._asked: Dict[tuple, float] = {}
        lib.ps_html_stored_facts_from_reads.restype = ctypes.c_int
        lib.ps_html_stored_facts_from_reads.argtypes = [vp, vp, vp, ctypes.c_int,
                                                        ctypes.POINTER(_PsHtmlStoredFacts)]

        self._volume_path = volume_path.encode()
        size = lib.ps_read_shared_config_volume_size(self._volume_path)
        if size == 0:
            raise ProviderSetupError(f"no volume size published for {volume_path}")
        # Over-allocated as the module does: an older initializer writes its
        # own struct's worth.
        self._config_storage = (ctypes.c_uint8 * (ctypes.sizeof(_PsCacheConfig) * 8))()
        config = _PsCacheConfig.from_buffer(self._config_storage)
        sized = getattr(lib, "ps_cache_config_init_sized", None)
        if sized is not None:
            sized.argtypes = [vp, ctypes.c_size_t]
            sized(ctypes.addressof(config), ctypes.sizeof(_PsCacheConfig))
        else:
            lib.ps_cache_config_init.argtypes = [vp]
            lib.ps_cache_config_init(ctypes.addressof(config))
        config.volume_path = self._volume_path
        config.volume_size = size
        config.ram_cache_size = 0
        self._config = config
        self.cache = ctypes.c_void_p()
        # One open to prove the volume can be read at all.
        self._open()
        self.close()

    def _open(self) -> None:
        # A handle held across another process's writes keeps the volume's
        # index as it was at the open, so every read takes a fresh handle.
        self.cache = ctypes.c_void_p()
        rc = self.lib.ps_cache_open(ctypes.addressof(self._config), ctypes.byref(self.cache))
        if rc != 0 or not self.cache:
            raise conf.ProviderUnsupported(f"cannot open the volume ({rc})")

    def close(self) -> None:
        if self.cache:
            self.lib.ps_cache_close(self.cache)
            self.cache = ctypes.c_void_p()

    def stored_entry(self, key) -> Optional[conf.StoredEntry]:
        self._open()
        try:
            return self._stored_entry(key)
        finally:
            self.close()

    def markdown_ready(self, key) -> bool:
        """Whether the copy is servable now. A stored page whose copy is not
        is asked for through the worker's socket, as the module asks when a
        request for the copy finds none (an agent request for a page this
        module stored for a host it vouched for); nothing passes through the
        server, so no counter moves."""
        self._open()
        try:
            ready, present = self._markdown_ready(key)
        finally:
            self.close()
        if present and not ready and self.ask_socket:
            now = time.monotonic()
            if now - self._asked.get(key, -ASK_INTERVAL_S) >= ASK_INTERVAL_S:
                self._asked[key] = now
                self._ask(key)
        return ready

    def parent_stale(self, key) -> bool:
        """Whether the stored page is past its lifetime now, by the
        freshness rule markdown_ready applies (False when none is stored)."""
        self._open()
        try:
            original = self._read(key, ORIGINAL_ID)
            if original is None:
                return False
            try:
                facts = _PsHtmlStoredFacts()
                facts.struct_size = ctypes.sizeof(_PsHtmlStoredFacts)
                if self.lib.ps_html_stored_facts_from_reads(
                        original, None, None, 0, ctypes.byref(facts)) != 0:
                    return False
                return time.time() - facts.stored_at >= facts.lifetime_s
            finally:
                self._free(original)
        finally:
            self.close()

    def coded_ready(self, key, codings) -> bool:
        """Whether the volume holds each named coded copy of the key's
        Markdown copy with bytes (an entry without bytes is the optimizer's
        record that the coding is not smaller)."""
        self._open()
        try:
            for coding in codings:
                read = self._read(key, CODED_IDS[coding])
                if read is None:
                    return False
                try:
                    data, size = ctypes.c_void_p(), ctypes.c_size_t(0)
                    if self.lib.ps_read_content(read, ctypes.byref(data),
                                                ctypes.byref(size)) != 0 or size.value == 0:
                        return False
                finally:
                    self._free(read)
            return True
        finally:
            self.close()

    def _ask(self, key) -> None:
        path, hostname, scheme, site = key
        n = _PsNotifyParams()
        self.lib.ps_notify_params_init_sized(ctypes.byref(n), ctypes.sizeof(_PsNotifyParams))
        n.url = scheme + b"://" + hostname + path
        n.hostname, n.scheme, n.site = hostname, scheme, site
        n.content_type = CONTENT_HTML
        n.agent_request = 1
        n.notify_flags = NOTIFY_FROM_MODULE_VOUCHED_STORED
        self.lib.ps_notify_worker_ex(self.ask_socket.encode(), ctypes.byref(n))

    def _read(self, key, alt_id: int) -> Optional[ctypes.c_void_p]:
        out = ctypes.c_void_p()
        rc = self.lib.ps_cache_read_alternate_site(self.cache, *key, alt_id, ctypes.byref(out))
        return out if rc == 0 and out else None

    def _free(self, *reads) -> None:
        for r in reads:
            if r is not None:
                self.lib.ps_read_free(r)

    def _block(self, key) -> Optional[ctypes.c_void_p]:
        out = ctypes.c_void_p()
        rc = self.lib.ps_headers_sidecar_read(self.cache, *key, ctypes.byref(out))
        return out if rc == 0 and out else None

    def _block_lines(self, block) -> HeaderLines:
        lines: HeaderLines = []
        for i in range(self.lib.ps_header_block_count(block)):
            name, nlen = ctypes.c_void_p(), ctypes.c_size_t()
            value, vlen = ctypes.c_void_p(), ctypes.c_size_t()
            if self.lib.ps_header_block_get(block, i, ctypes.byref(name), ctypes.byref(nlen),
                                            ctypes.byref(value), ctypes.byref(vlen)) == 0:
                lines.append((ctypes.string_at(name, nlen.value).decode("latin-1"),
                              ctypes.string_at(value, vlen.value).decode("latin-1")))
        return lines

    def _stored_entry(self, key) -> Optional[conf.StoredEntry]:
        original = self._read(key, ORIGINAL_ID)
        if os.environ.get("PAGESPEED_DHC_DEBUG"):
            print(f"dhc stored_entry {key!r}: {original is not None}", flush=True)
        if original is None:
            return None
        try:
            lifetime = int(self.lib.ps_read_origin_max_age(original))
            block = self._block(key)
            sidecar = None
            if block is not None:
                try:
                    sidecar = self._block_lines(block)
                finally:
                    self.lib.ps_header_block_free(block)
            return conf.StoredEntry(lifetime_s=lifetime, sidecar=sidecar)
        finally:
            self._free(original)

    def _markdown_ready(self, key) -> Tuple[bool, bool]:
        original = self._read(key, ORIGINAL_ID)
        markdown = self._read(key, MARKDOWN_ID)
        withheld = self._read(key, WITHHELD_ID)
        block = None
        try:
            if original is None:
                return False, False
            if markdown is None:
                if os.environ.get("PAGESPEED_DHC_DEBUG"):
                    print(f"dhc markdown_ready {key!r}: original={original is not None} "
                          f"markdown={markdown is not None}", flush=True)
                return False, True
            block = self._block(key)
            paired = block is not None and self.lib.ps_header_block_pairing(
                block, self.lib.ps_read_origin_html_hash(original)) == SIDECAR_PAIRED
            facts = _PsHtmlStoredFacts()
            facts.struct_size = ctypes.sizeof(_PsHtmlStoredFacts)
            rc = self.lib.ps_html_stored_facts_from_reads(
                original, markdown, withheld, 1 if paired else 0, ctypes.byref(facts))
            if os.environ.get("PAGESPEED_DHC_DEBUG"):
                print(f"dhc markdown_ready {key[0]!r}: rc={rc} paired={paired} "
                      f"withheld={withheld is not None} flags={facts.flags:#x}", flush=True)
            if rc != 0:
                return False, True
            need = FACTS_PRESENT | FACTS_VARIANT_PRESENT | FACTS_BINDING_LIVE
            if (facts.flags & need) != need:
                return False, True
            if facts.flags & (FACTS_WITHHELD | FACTS_NEEDS_VALIDATION):
                return False, True
            if time.time() - facts.stored_at >= facts.lifetime_s:
                return False, True
            epoch = ctypes.c_uint64(0)
            if self.lib.ps_cache_read_site_purge_epoch(self.cache, key[3],
                                                       ctypes.byref(epoch)) != 0:
                return False, True
            if facts.stored_at <= epoch.value:
                return False, True
            data, size = ctypes.c_void_p(), ctypes.c_size_t()
            if self.lib.ps_read_content(markdown, ctypes.byref(data), ctypes.byref(size)) != 0:
                return False, True
            return size.value > 0, True
        finally:
            if block is not None:
                self.lib.ps_header_block_free(block)
            self._free(original, markdown, withheld)


# ---------------------------------------------------------------------------
# The lane's test filter module


def _build_lane_filters(nginx_bin: str, nginx_src: str, out_dir: str) -> Dict[str, str]:
    """Builds test/system/nginx_lane_filter (and, when they build, nginx's own
    sub and gunzip filters) as dynamic modules for this nginx. Returns
    name -> .so."""
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    lane_src = os.path.join(here, "nginx_lane_filter")
    done = os.path.join(out_dir, "modules")
    built = {}
    for name in LANE_FILTERS:
        path = os.path.join(done, f"{name}.so")
        if os.path.exists(path):
            built[name] = path
    gunzip_c = os.path.join(nginx_src, "src/http/modules/ngx_http_gunzip_filter_module.c")
    auth_c = os.path.join(nginx_src, "src/http/modules/ngx_http_auth_request_module.c")
    addition_c = os.path.join(nginx_src, "src/http/modules/ngx_http_addition_filter_module.c")
    realip_c = os.path.join(nginx_src, "src/http/modules/ngx_http_realip_module.c")
    if "ngx_http_lane_filter_module" in built and all(
            name in built or not os.path.exists(c) for name, c in (
                ("ngx_http_gunzip_filter_module", gunzip_c),
                ("ngx_http_auth_request_module", auth_c),
                ("ngx_http_addition_filter_module", addition_c),
                ("ngx_http_realip_module", realip_c))):
        return built
    version = subprocess.run([nginx_bin, "-V"], capture_output=True, text=True)
    args = []
    for line in version.stderr.splitlines():
        if line.startswith("configure arguments:"):
            args = line[len("configure arguments:"):].split()
    if "--with-compat" not in args:
        raise ProviderSetupError("the lane nginx is not built --with-compat")

    sub_dir = os.path.join(out_dir, "sub_addon")
    os.makedirs(sub_dir, exist_ok=True)
    sub_c = os.path.join(nginx_src, "src/http/modules/ngx_http_sub_filter_module.c")
    if os.path.exists(sub_c):
        shutil.copy(sub_c, sub_dir)
        with open(os.path.join(sub_dir, "config"), "w") as f:
            f.write("ngx_addon_name=ngx_http_sub_filter_module\n"
                    "ngx_module_type=HTTP_FILTER\n"
                    "ngx_module_name=ngx_http_sub_filter_module\n"
                    "ngx_module_srcs=\"$ngx_addon_dir/ngx_http_sub_filter_module.c\"\n"
                    ". auto/module\n")

    gunzip_dir = os.path.join(out_dir, "gunzip_addon")
    os.makedirs(gunzip_dir, exist_ok=True)
    if os.path.exists(gunzip_c):
        shutil.copy(gunzip_c, gunzip_dir)
        with open(os.path.join(gunzip_dir, "config"), "w") as f:
            f.write("ngx_addon_name=ngx_http_gunzip_filter_module\n"
                    "ngx_module_type=HTTP_FILTER\n"
                    "ngx_module_name=ngx_http_gunzip_filter_module\n"
                    "ngx_module_srcs=\"$ngx_addon_dir/ngx_http_gunzip_filter_module.c\"\n"
                    "ngx_module_libs=-lz\n"
                    ". auto/module\n")

    auth_dir = os.path.join(out_dir, "auth_request_addon")
    os.makedirs(auth_dir, exist_ok=True)
    if os.path.exists(auth_c):
        shutil.copy(auth_c, auth_dir)
        with open(os.path.join(auth_dir, "config"), "w") as f:
            f.write("ngx_addon_name=ngx_http_auth_request_module\n"
                    "ngx_module_type=HTTP\n"
                    "ngx_module_name=ngx_http_auth_request_module\n"
                    "ngx_module_srcs=\"$ngx_addon_dir/ngx_http_auth_request_module.c\"\n"
                    ". auto/module\n")

    addition_dir = os.path.join(out_dir, "addition_addon")
    os.makedirs(addition_dir, exist_ok=True)
    if os.path.exists(addition_c):
        shutil.copy(addition_c, addition_dir)
        with open(os.path.join(addition_dir, "config"), "w") as f:
            f.write("ngx_addon_name=ngx_http_addition_filter_module\n"
                    "ngx_module_type=HTTP_FILTER\n"
                    "ngx_module_name=ngx_http_addition_filter_module\n"
                    "ngx_module_srcs=\"$ngx_addon_dir/ngx_http_addition_filter_module.c\"\n"
                    ". auto/module\n")

    realip_dir = os.path.join(out_dir, "realip_addon")
    os.makedirs(realip_dir, exist_ok=True)
    if os.path.exists(realip_c):
        shutil.copy(realip_c, realip_dir)
        with open(os.path.join(realip_dir, "config"), "w") as f:
            f.write("ngx_addon_name=ngx_http_realip_module\n"
                    "ngx_module_type=HTTP\n"
                    "ngx_module_name=ngx_http_realip_module\n"
                    "ngx_module_srcs=\"$ngx_addon_dir/ngx_http_realip_module.c\"\n"
                    ". auto/module\n")

    def attempt(addons: List[str]) -> bool:
        tree = os.path.join(out_dir, "nginx-src")
        shutil.rmtree(tree, ignore_errors=True)
        shutil.copytree(nginx_src, tree, symlinks=True,
                        ignore=shutil.ignore_patterns("objs"))
        cmd = ["./configure"] + args
        for a in addons:
            cmd.append(f"--add-dynamic-module={a}")
        log = open(os.path.join(out_dir, "build.log"), "a")
        try:
            if subprocess.run(cmd, cwd=tree, stdout=log, stderr=log).returncode != 0:
                return False
            if subprocess.run(["make", "-j8", "modules"], cwd=tree, stdout=log,
                              stderr=log).returncode != 0:
                return False
        finally:
            log.close()
        os.makedirs(done, exist_ok=True)
        for so in os.listdir(os.path.join(tree, "objs")):
            if so.endswith(".so"):
                shutil.copy(os.path.join(tree, "objs", so), done)
        return True

    extra = []
    if os.path.exists(auth_c) and "--with-http_auth_request_module" not in args:
        extra.append(auth_dir)
    if os.path.exists(addition_c) and "--with-http_addition_module" not in args:
        extra.append(addition_dir)
    if os.path.exists(realip_c) and "--with-http_realip_module" not in args:
        extra.append(realip_dir)
    if not (os.path.exists(sub_c) and os.path.exists(gunzip_c) and extra
            and attempt([lane_src, sub_dir, gunzip_dir] + extra)) and not (
            os.path.exists(sub_c) and os.path.exists(gunzip_c)
            and attempt([lane_src, sub_dir, gunzip_dir])):
        if not (os.path.exists(sub_c) and attempt([lane_src, sub_dir])):
            if not attempt([lane_src]):
                raise ProviderSetupError(
                    f"cannot build the lane filter module (see {out_dir}/build.log)")
    for name in LANE_FILTERS:
        path = os.path.join(done, f"{name}.so")
        if os.path.exists(path):
            built[name] = path
    return built


# ---------------------------------------------------------------------------
# The servers


class _Instance:
    def __init__(self, name: str, root: str, ports: Dict[str, int]) -> None:
        self.name = name
        self.root = root
        self.ports = ports
        self.conf_path = os.path.join(root, "nginx.conf")
        self.pid_path = os.path.join(root, "nginx.pid")
        self.generation = 0
        # The configuration just written, less its per-row names.
        self.shape: Optional[str] = None
        # Requests this provider sent the instance since the row's setup,
        # and where the row's part of its access log starts.
        self.sent = 0
        self.purges = 0
        self.log_offset = 0
        for d in ("logs", "client_body_temp", "proxy_temp", "fastcgi_temp",
                  "uwsgi_temp", "scgi_temp"):
            os.makedirs(os.path.join(root, d), exist_ok=True)

    def master_pid(self) -> Optional[int]:
        try:
            with open(self.pid_path) as f:
                pid = int(f.read().strip())
        except (OSError, ValueError):
            return None
        if pid <= 1:
            return None
        return pid if _pid_is(pid, self.conf_path) else None


class NginxProvider(conf.Provider):
    port = "nginx"
    read_queue_capacity = READ_QUEUE_CAPACITY

    def __init__(self) -> None:
        self.nginx_bin = _env("PAGESPEED_DHC_NGINX_BINARY")
        # The configuration shapes `nginx -t` passed (_reload_instances).
        self.tested_shapes: Set[str] = set()
        self.module = _env("PAGESPEED_DHC_MODULE")
        self.daemon_dir = _env("PAGESPEED_DHC_DAEMON_DIR")
        self.dir = _env("PAGESPEED_DHC_DIR")
        nginx_src = _env("PAGESPEED_DHC_NGINX_SRC")
        base = int(_env("PAGESPEED_DHC_PORT_BASE"))
        for path in (self.nginx_bin, self.module,
                     os.path.join(self.daemon_dir, "factory_worker"),
                     os.path.join(self.daemon_dir, "libpagespeed.so")):
            if not os.path.exists(path):
                raise ProviderSetupError(f"{path} does not exist")
        os.makedirs(self.dir, exist_ok=True)
        self.hold_file = os.path.join(self.dir, "commit.hold")
        self.read_hold_file = os.path.join(self.dir, "serve-read.hold")
        self.record_hits_file = os.path.join(self.dir, "record-hits.on")
        self.forbidden_line_file = os.path.join(self.dir, "forbidden-line.on")
        for path in (self.hold_file, self.read_hold_file, self.record_hits_file,
                     self.forbidden_line_file):
            if os.path.exists(path):
                os.unlink(path)
        self.reads_held = False
        self.preload = os.environ.get("PAGESPEED_DHC_NGINX_PRELOAD", "")
        self.cache_dir = os.path.join(self.dir, "file_cache")
        self.flush_cache_dir = os.path.join(self.dir, "file_cache_flush")
        for d in (self.cache_dir, self.flush_cache_dir):
            shutil.rmtree(d, ignore_errors=True)
            os.makedirs(d)
        self.filters = _build_lane_filters(self.nginx_bin, nginx_src,
                                           os.path.join(self.dir, "lane_filter"))
        version = subprocess.run([self.nginx_bin, "-V"], capture_output=True, text=True)
        self.auth_request_built_in = "--with-http_auth_request_module" in version.stderr
        self.realip_built_in = "--with-http_realip_module" in version.stderr
        self._make_cert()
        self.origin_port = base
        self.instances = {
            "a": _Instance("a", os.path.join(self.dir, "nginx_a"),
                           {"tls": base + 1, "plain": base + 2, "inner": base + 3,
                            "probe": base + 4}),
            "b": _Instance("b", os.path.join(self.dir, "nginx_b"),
                           {"tls": base + 5, "plain": base + 6, "inner": base + 7,
                            "probe": base + 8}),
        }
        self._row_seq = itertools.count(1)
        self._started: List[Tuple[int, str]] = []
        atexit.register(self.shutdown)
        self._start_origin()
        self.adversarial_port = base + 9
        self.adversarial = adversarial.AdversarialOrigin(port=self.adversarial_port)
        # The front controller's FastCGI pool: the scripts are the
        # adversarial origin's (/fc/index.php and its siblings), or the row's
        # origin for a row with a fixed response.
        fcgi = adversarial.fastcgi()
        self.fcgi_adversarial_port = base + 10
        self.fcgi_origin_port = base + 11
        self._fcgi_servers = [
            fcgi.serve_in_thread("127.0.0.1", self.fcgi_adversarial_port,
                                 "127.0.0.1", self.adversarial_port)[0],
            fcgi.serve_in_thread("127.0.0.1", self.fcgi_origin_port,
                                 "127.0.0.1", self.origin_port)[0],
        ]
        self.uses_adversarial = False
        self.protect_variant: Optional[str] = None
        self._start_worker()
        self.volume = _Volume(os.path.join(self.daemon_dir, "libpagespeed.so"),
                              self.volume_path)
        self.volume.ask_socket = self.socket_path
        self.row = None
        self.live: dict = {}
        self.mode = "off"
        self._write_configs(None)
        for inst in self.instances.values():
            self._start_nginx(inst)
        # This start made the cache directory's table of integrity hashes, and
        # a page stored in that second is not used (see setup): the first row
        # starts in the next second.
        time.sleep(int(time.time()) + 1.05 - time.time())

    # ---- process management

    def _make_cert(self) -> None:
        self.cert = os.path.join(self.dir, "server.crt")
        self.key = os.path.join(self.dir, "server.key")
        if os.path.exists(self.cert) and os.path.exists(self.key):
            return
        subprocess.run(
            ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-keyout", self.key,
             "-out", self.cert, "-days", "30", "-nodes", "-subj", f"/CN={ROW_HOST}"],
            check=True, capture_output=True)

    def _start_origin(self) -> None:
        self.origin = _OriginState()
        handler = type("_RowOriginHandler", (_OriginHandler,), {"state": self.origin})
        self._origin_server = ThreadingHTTPServer(("127.0.0.1", self.origin_port), handler)
        self._origin_server.daemon_threads = True
        threading.Thread(target=self._origin_server.serve_forever, daemon=True).start()

    def _start_worker(self, fresh: bool = True,
                      levels: Tuple[int, int] = (WORKER_GZIP_LEVEL, WORKER_BROTLI_LEVEL)) -> None:
        """Start the worker; `fresh` on an empty volume, else on the one it
        had, with the compression levels (gzip, brotli) given."""
        wdir = os.path.join(self.dir, "worker")
        cache_root = os.path.join(wdir, "cache")
        if fresh:
            shutil.rmtree(wdir, ignore_errors=True)
            os.makedirs(cache_root)
        self.socket_path = os.path.join(wdir, "notify.sock")
        self.volume_path = os.path.join(cache_root, "cache")
        if not fresh and os.path.exists(self.socket_path):
            os.unlink(self.socket_path)
        self.worker_levels = levels
        log = open(os.path.join(self.dir, "worker.log"), "a")
        proc = subprocess.Popen(
            [os.path.join(self.daemon_dir, "factory_worker"),
             "--cache-dir", cache_root, "--socket", self.socket_path,
             "--cache-size", "536870912", "--html-mode", "full",
             "--agent-optimize", "--log-level", "info",
             "--gzip-level", str(levels[0]), "--brotli-level", str(levels[1])],
            stdout=log, stderr=log, stdin=subprocess.DEVNULL, start_new_session=True,
            env=dict(os.environ, LD_LIBRARY_PATH=self.daemon_dir))
        self._started.append((proc.pid, "factory_worker"))
        self._worker = proc
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            shared = False
            for dirpath, _, files in os.walk(wdir):
                if "pagespeed-shared.conf" in files:
                    shared = True
            if os.path.exists(self.socket_path) and shared:
                return
            if proc.poll() is not None:
                break
            time.sleep(0.2)
        raise ProviderSetupError(f"the optimizer worker did not start (see {self.dir}/worker.log)")

    def _nginx_env(self) -> Dict[str, str]:
        env = dict(os.environ)
        env["LD_LIBRARY_PATH"] = self.daemon_dir + (
            ":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
        env[HOLD_ENV] = self.hold_file
        env[READ_HOLD_ENV] = self.read_hold_file
        env[RECORD_HITS_ENV] = self.record_hits_file
        env[FORBIDDEN_LINE_ENV] = self.forbidden_line_file
        if self.preload:
            # The masters only (their workers inherit it), never this process.
            env["LD_PRELOAD"] = self.preload
            env["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=1"
        return env

    def _nginx(self, inst: _Instance, *args: str) -> subprocess.CompletedProcess:
        return subprocess.run([self.nginx_bin, "-p", inst.root, "-c", inst.conf_path, *args],
                              capture_output=True, text=True, env=self._nginx_env())

    def _start_nginx(self, inst: _Instance) -> None:
        r = self._nginx(inst)
        if r.returncode != 0:
            raise ProviderSetupError(f"nginx {inst.name} did not start: {r.stderr.strip()}")
        pid = inst.master_pid()
        if pid is None:
            raise ProviderSetupError(f"nginx {inst.name} wrote no pid file")
        self._started.append((pid, inst.conf_path))
        self._wait_generation(inst)

    def _accepting_workers(self, inst: _Instance) -> int:
        """Worker processes of the instance's master that still accept."""
        master = inst.master_pid()
        if master is None:
            return 0
        n = 0
        for pid in os.listdir("/proc"):
            if not pid.isdigit():
                continue
            try:
                with open(f"/proc/{pid}/stat") as f:
                    ppid = int(f.read().rsplit(")", 1)[1].split()[1])
                with open(f"/proc/{pid}/cmdline", "rb") as f:
                    cmd = f.read().replace(b"\0", b" ").strip()
            except (OSError, ValueError, IndexError):
                continue
            if ppid == master and cmd == b"nginx: worker process":
                n += 1
        return n

    def _wait_generation(self, inst: _Instance) -> None:
        start = time.monotonic()
        deadline = start + RELOAD_TIMEOUT_S
        last_gen: Optional[str] = None
        accepting: Optional[int] = None
        last_error: Optional[str] = None
        while time.monotonic() < deadline:
            # What the most recent probe saw, and nothing an earlier one did.
            last_gen = accepting = last_error = None
            try:
                conn = http.client.HTTPConnection("127.0.0.1", inst.ports["probe"], timeout=5)
                conn.request("GET", "/__dhc_probe", headers={"Host": "localhost"})
                r = conn.getresponse()
                r.read()
                conn.close()
                last_gen = r.getheader("X-Dhc-Gen", "")
                # The new generation answers, but a worker of an older one
                # keeps accepting on the shared listeners until it starts to
                # exit (closes them and retitles itself "... is shutting
                # down"); a row request it took would run the previous row's
                # configuration. So the new generation counts only once it is
                # the one accepting worker left.
                if last_gen == str(inst.generation):
                    accepting = self._accepting_workers(inst)
                    if accepting == 1:
                        return
            except OSError as e:
                last_error = repr(e)
            time.sleep(0.05)
        raise conf.ProviderUnsupported(generation_timeout_message(
            inst.name, inst.generation, time.monotonic() - start, last_gen, accepting,
            last_error, conf.host_load_snapshot()))

    def _reload(self) -> None:
        self._write_configs(self.row)
        self._reload_instances()

    def _reload_instances(self) -> None:
        """Both instances on the configuration just written. What
        `nginx -s reload` does, without loading the whole configuration in a
        process of its own first: SIGHUP to each instance's master (the pid
        its pid file names, checked to be that instance's master). A master
        whose new configuration does not load keeps the old one, so a
        configuration shape not tested yet is tested first (`nginx -t`), and
        a reload that still never serves the new generation is named by
        `nginx -t` too."""
        for inst in self.instances.values():
            shape = inst.shape
            if shape is None or shape not in self.tested_shapes:
                r = self._nginx(inst, "-t")
                if r.returncode != 0:
                    raise conf.ProviderUnsupported(
                        f"nginx {inst.name} reload: {r.stderr.strip()[-1500:]}")
                if shape is not None:
                    self.tested_shapes.add(shape)
        for inst in self.instances.values():
            pid = inst.master_pid()
            if pid is None:
                raise conf.ProviderUnsupported(f"nginx {inst.name}: no master to reload")
            os.kill(pid, signal.SIGHUP)
        for inst in self.instances.values():
            try:
                self._wait_generation(inst)
            except conf.ProviderUnsupported as e:
                r = self._nginx(inst, "-t")
                if r.returncode != 0:
                    raise conf.ProviderUnsupported(
                        f"nginx {inst.name} reload: {r.stderr.strip()}") from e
                raise

    def shutdown(self) -> None:
        for server in getattr(self, "_fcgi_servers", []):
            server.shutdown()
            server.server_close()
        self._fcgi_servers = []
        for inst in self.instances.values():
            pid = inst.master_pid()
            if pid is not None and (pid, inst.conf_path) in self._started:
                os.kill(pid, signal.SIGQUIT)
                for _ in range(100):
                    if not _pid_is(pid, inst.conf_path):
                        break
                    time.sleep(0.1)
        if getattr(self, "volume", None) is not None:
            self.volume.close()
        worker = getattr(self, "_worker", None)
        if worker is not None and worker.poll() is None and _pid_is(worker.pid, "factory_worker"):
            worker.terminate()
            try:
                worker.wait(10)
            except subprocess.TimeoutExpired:
                worker.kill()
        server = getattr(self, "_origin_server", None)
        if server is not None:
            server.shutdown()
            server.server_close()
            self._origin_server = None
        adv = getattr(self, "adversarial", None)
        if adv is not None:
            adv.stop()
            self.adversarial = None
        self._started = []

    # ---- configuration

    def _uses_flush_file(self, live: dict) -> bool:
        for step in live.get("steps", []):
            for op in step.get("pre", []):
                if op.get("purge_global", {}).get("via") == "flush_file":
                    return True
        return False

    def _row_server(self, inst: _Instance, live: dict) -> Tuple[str, Set[str]]:
        """The row's server block (and any server it needs behind it)."""
        applied: Set[str] = set()
        vhost = live.get("vhost", {})
        p = inst.ports
        default = " default_server" if vhost.get("default_vhost") else ""
        if "default_vhost" in vhost:
            applied.add("default_vhost")
        alias = vhost.get("alias", [])
        names = [ROW_HOST] + ([alias] if isinstance(alias, str) else list(alias))
        if "alias" in vhost:
            applied.add("alias")
        upstream = f"http://127.0.0.1:{self.origin_port}"
        if self.uses_adversarial:
            upstream = f"http://127.0.0.1:{self.adversarial_port}"
        inner = ""
        if vhost.get("chained_module_origin"):
            applied.add("chained_module_origin")
            upstream = f"http://127.0.0.1:{p['inner']}"
            inner = f"""
    server {{
        listen 127.0.0.1:{p['inner']};
        server_name {ROW_HOST};
        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed CacheFragment {self.fragment}-inner;
        pagespeed AgentOptimize on;
        pagespeed DaemonHtmlCache serve-variants;
        location / {{
            proxy_pass http://127.0.0.1:{self.origin_port};
            proxy_set_header Host $host;
        }}
    }}
"""
        lines: List[str] = []
        flush = self._uses_flush_file(live)
        if flush:
            lines += ["pagespeed EnableCachePurge off;",
                      f"pagespeed FileCachePath {self.flush_cache_dir};"]
        else:
            lines += ["pagespeed EnableCachePurge on;", "pagespeed PurgeMethod PURGE;"]
        lines.append(f"pagespeed DaemonHtmlCache {self.mode};")
        if "mode" in live:
            applied.add("mode")
        lines.append(f"pagespeed AgentOptimize {'on' if live.get('agent_optimize') else 'off'};")
        if "agent_optimize" in live:
            applied.add("agent_optimize")
        for name, value in vhost.get("header_add", []):
            lines.append(f'add_header {name} "{value}";')
        if "header_add" in vhost:
            applied.add("header_add")
        for name, value in vhost.get("header_always", []):
            lines.append(f'add_header {name} "{value}" always;')
        if "header_always" in vhost:
            applied.add("header_always")
        if "expires" in vhost:
            lines.append(f"expires {vhost['expires']};")
            applied.add("expires")
        if "in_place" in vhost:
            ip = vhost["in_place"]
            if "enabled" in ip:
                lines.append(
                    f"pagespeed InPlaceResourceOptimization {'on' if ip['enabled'] else 'off'};")
            if "s_maxage" in ip:
                lines.append("pagespeed InPlaceResourceOptimization on;")
                lines.append(f"pagespeed InPlaceSMaxAgeSec {int(ip['s_maxage'])};")
            applied.add("in_place")
        if vhost.get("gunzip"):
            if "ngx_http_gunzip_filter_module" not in self.filters:
                raise conf.ProviderUnsupported("nginx's gunzip filter did not build")
            lines.append("gunzip on;")
            applied.add("gunzip")
        cm = vhost.get("compress_markdown")
        if cm:
            lines += ["gzip on;", "gzip_types text/markdown;", "gzip_vary on;",
                      "gzip_min_length 1;"]
            if isinstance(cm, dict) and cm.get("ignores_no_compress"):
                lines.append("lane_filter_force_encoding on;")
            applied.add("compress_markdown")
        if vhost.get("merge_slashes") is False:
            lines.append("merge_slashes off;")
            applied.add("merge_slashes")
        elif "merge_slashes" in vhost:
            applied.add("merge_slashes")
        if "respect_xfp" in vhost:
            if vhost["respect_xfp"]:
                lines.append("pagespeed RespectXForwardedProto on;")
            applied.add("respect_xfp")
        if "poll_interval_s" in vhost:
            lines.append(f"pagespeed CacheFlushPollIntervalSec {int(vhost['poll_interval_s'])};")
            applied.add("poll_interval_s")
        lines += self._serve_lines(vhost, applied)
        tpf = vhost.get("third_party_filter")
        if tpf:
            for name, value in tpf.get("adds", []):
                lines.append(f'lane_filter_add_header {name} "{value}";')
            if "rewrites_body" in tpf:
                if "ngx_http_sub_filter_module" in self.filters:
                    lines += [f"sub_filter_types {tpf['rewrites_body']};",
                              "sub_filter_once off;", "sub_filter ' ' '  ';"]
                else:
                    lines.append(f"lane_filter_rewrite_body {tpf['rewrites_body']};")
            applied.add("third_party_filter")

        for name in vhost.get("proxy_hide", []):
            lines.append(f"proxy_hide_header {name};")
        if "proxy_hide" in vhost:
            applied.add("proxy_hide")
        for name, value in vhost.get("trailer", []):
            lines.append(f'add_trailer {name} "{value}" always;')
        if "trailer" in vhost:
            applied.add("trailer")

        proxy = f"proxy_pass {upstream};\n            proxy_set_header Host $host;"
        guard, guard_locations = self._protect_lines(vhost, applied)
        if vhost.get("mirror"):
            # Each request mirrored to a location of its own: a subrequest
            # whose answer is thrown away.
            guard += "\n            mirror /__dhc_mirror;"
        if "mirror" in vhost:
            applied.add("mirror")
        if vhost.get("auth_request_allow"):
            if ("ngx_http_auth_request_module" not in self.filters
                    and not self.auth_request_built_in):
                raise conf.ProviderUnsupported("nginx's auth_request module did not build")
            guard += "\n            auth_request /__dhc_auth_allow;"
        if "auth_request_allow" in vhost:
            applied.add("auth_request_allow")
        if vhost.get("post_action"):
            # The request lives on after its answer: post_action asks a
            # location the origin holds (/slow) until the row releases it.
            guard += "\n            post_action /__dhc_post_action;"
            guard_locations.append(f"""
        location = /__dhc_post_action {{
            internal;
            proxy_pass http://127.0.0.1:{self.adversarial_port}/slow;
            proxy_set_header Host $host;
        }}""")
            applied.add("post_action")
        elif "post_action" in vhost:
            applied.add("post_action")
        fc_http = ""
        if vhost.get("front_controller"):
            fc_http, locations = self._front_controller(
                vhost["front_controller"], guard, proxy)
            applied.add("front_controller")
        elif vhost.get("named_location"):
            # The page comes from a named location, after an internal
            # redirect: try_files finds no file and falls back to @app.
            locations = [f"""
        location / {{
            root {self.dir}/empty-root;
            try_files /nonexistent @app;
        }}
        location @app {{
            {proxy}
        }}"""]
            os.makedirs(os.path.join(self.dir, "empty-root"), exist_ok=True)
            applied.add("named_location")
        elif vhost.get("error_page"):
            # The page comes through error_page: the static handler finds no
            # file and answers 404, which error_page re-routes to @app; the
            # response says it took that route.
            locations = [f"""
        location / {{
            root {self.dir}/empty-root;
            error_page 404 = @app;
        }}
        location @app {{
            add_header X-Lane-Rerouted error_page;
            {proxy}
        }}"""]
            os.makedirs(os.path.join(self.dir, "empty-root"), exist_ok=True)
            applied.add("error_page")
        else:
            locations = [f"""
        location / {{
            {guard}
            {proxy}
        }}"""]
        locations += guard_locations
        if vhost.get("ssi"):
            # An include target that answers with an empty body.
            locations.append("""
        location = /__dhc_empty {
            return 200 "";
        }""")
        if vhost.get("mirror"):
            # The mirror's answer comes from the origin after a short pause,
            # so its header passes while the page it mirrors is still being
            # recorded.
            locations.append(f"""
        location = /__dhc_mirror {{
            internal;
            proxy_pass http://127.0.0.1:{self.adversarial_port}/mirror-target;
            proxy_set_header Host $host;
        }}""")
        if vhost.get("auth_request_allow"):
            locations.append("""
        location = /__dhc_auth_allow {
            internal;
            return 204;
        }""")
        so = vhost.get("subrequest_output")
        if so in ("add_after_body", "add_before_body"):
            where = so[len("add_"):]
            text = where.replace("_", "-")
            locations.append(f"""
        location = /__dhc_{where} {{
            return 200 "<p>{text}-output</p>";
        }}""")
        if vhost.get("probe_204"):
            # A location the rewriter never touches, for the load rows'
            # latency probe.
            locations.append("""
        location = /__probe {
            return 204;
        }""")
            applied.add("probe_204")
        if "serve_read_delay_ms" in vhost:
            applied.add("serve_read_delay_ms")  # written by _write_configs
        auth = vhost.get("auth")
        if isinstance(auth, str):
            pass  # the whole server (_protect_lines)
        elif auth:
            htpasswd = os.path.join(self.dir, f"htpasswd-{self.fragment}")
            with open(htpasswd, "w") as f:
                f.write(f"{auth['user']}:{{PLAIN}}{auth['password']}\n")
            locations.append(f"""
        location {auth['location']} {{
            auth_basic "lane";
            auth_basic_user_file {htpasswd};
            {proxy}
        }}""")
            applied.add("auth")
        off = vhost.get("pagespeed_off_location")
        if off:
            locations.append(f"""
        location {off} {{
            pagespeed off;
            {proxy}
        }}""")
            applied.add("pagespeed_off_location")
        agent_off = vhost.get("agent_optimize_off_location")
        if agent_off:
            locations.append(f"""
        location {agent_off} {{
            pagespeed AgentOptimize off;
            {proxy}
        }}""")
            applied.add("agent_optimize_off_location")
        ignore = vhost.get("ignore_client_directives")
        if ignore:
            path, value = ignore["location"]
            lines.append(f"pagespeed IgnoreClientDirectives {ignore['server']};")
            locations.append(f"""
        location {path} {{
            pagespeed IgnoreClientDirectives {value};
            {proxy}
        }}""")
            applied.add("ignore_client_directives")
        body = "\n        ".join(lines)
        front = ""
        tls_listen = f"listen 127.0.0.1:{p['tls']} ssl{default};"
        if vhost.get("tls_front"):
            # The TLS listener belongs to a front that terminates TLS and
            # reaches the row's server over plain HTTP, saying which scheme
            # the client used.
            tls_listen = ""
            front = f"""
    server {{
        listen 127.0.0.1:{p['tls']} ssl{default};
        server_name {' '.join(names)};
        ssl_certificate {self.cert};
        ssl_certificate_key {self.key};
        pagespeed off;
        location / {{
            proxy_pass http://127.0.0.1:{p['plain']};
            proxy_set_header Host $host;
            proxy_set_header X-Forwarded-Proto $scheme;
            proxy_buffering off;
        }}
    }}
"""
            applied.add("tls_front")
        elif "tls_front" in vhost:
            applied.add("tls_front")
        server = f"""
    server {{
        {tls_listen}
        listen 127.0.0.1:{p['plain']}{default};
        server_name {' '.join(names)};
        ssl_certificate {self.cert};
        ssl_certificate_key {self.key};

        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        pagespeed CacheFragment {self.fragment};
        pagespeed DaemonSocketPath {self.socket_path};
        pagespeed DaemonVolumePath {self.volume_path};
        {body}

        location ~ "^/pagespeed_admin" {{ }}
        location ~ "^/pagespeed_global_admin" {{ }}
        location /pagespeed_statistics {{ }}
        {''.join(locations)}
    }}
{front}{inner}"""
        return fc_http + server, applied

    def _fastcgi(self, script: str = "$uri") -> str:
        """The FastCGI gateway to the row's responder, the script named by
        `script` (SCRIPT_NAME; the responder asks its origin for it)."""
        port = self.fcgi_adversarial_port if self.uses_adversarial else self.fcgi_origin_port
        return f"""fastcgi_pass 127.0.0.1:{port};
            fastcgi_param SCRIPT_NAME {script};
            fastcgi_param REQUEST_METHOD $request_method;
            fastcgi_param QUERY_STRING $query_string;
            fastcgi_param REQUEST_URI $request_uri;
            fastcgi_param CONTENT_TYPE $content_type;
            fastcgi_param CONTENT_LENGTH $content_length;
            fastcgi_param PATH_INFO $fastcgi_path_info;"""

    def _front_controller(self, shape: str, guard: str, proxy: str) -> Tuple[str, List[str]]:
        """The front_controller knob (FRONT_CONTROLLER_SHAPES): the http-level
        lines it needs (a map) and the row server's locations."""
        if shape not in FRONT_CONTROLLER_SHAPES:
            raise conf.ProviderUnsupported(f"front_controller {shape!r}")
        root = os.path.join(self.dir, f"fc-root-{self.fragment}")
        os.makedirs(os.path.join(root, "fc"), exist_ok=True)
        # The script files try_files and index look for; their content is
        # never read (the gateway asks the responder).
        for name in ("index.php", "alt.php", "short.php"):
            with open(os.path.join(root, "fc", name), "w") as f:
                f.write("")
        http = ""
        php_extra = ""
        fallback = "/fc/index.php?$args"
        client = f"try_files $uri $uri/ {fallback};"
        extra: List[str] = []
        # The row's own map variable (each row's configuration is new).
        var = "$fc_target_" + self.fragment.split("-")[1]
        own_php = False
        if shape == "wordpress-short":
            client = "try_files $uri $uri/ /fc/short.php?$args;"
        elif shape == "wordpress-target-denied":
            php_extra = "deny all;"
        elif shape == "wordpress-target-auth":
            php_extra = ('auth_basic "lane";\n            '
                         f"auth_basic_user_file {self._htpasswd()};")
        elif shape == "wordpress-target-auth-request":
            if ("ngx_http_auth_request_module" not in self.filters
                    and not self.auth_request_built_in):
                raise conf.ProviderUnsupported("nginx's auth_request module did not build")
            php_extra = "auth_request /__dhc_fc_auth;"
            extra.append("""
        location = /__dhc_fc_auth {
            internal;
            return 403;
        }""")
        elif shape == "wordpress-index":
            # try_files answers a directory URL without a trailing slash
            # from $uri/ (no redirect), then index sends it to the script.
            client = f"index index.php;\n            {client}"
        elif shape == "post-rewrite":
            # A POST (or a request marked X-Test-Variant: b) is rewritten to
            # the script before the serve point; anything else takes the
            # try_files hop.
            client = (f"if ($request_method = POST) {{ rewrite ^ {fallback} last; }}\n"
                      f"            if ($http_x_test_variant = b) {{ rewrite ^ {fallback} last; }}\n"
                      f"            {client}")
        elif shape == "rewrite-break-first":
            # The client URL's location rewrites with break, then try_files.
            client = f"rewrite ^/blog/(.*)$ /b2/$1 break;\n            {client}"
        elif shape == "rewrite-break-hop":
            # The hop's own location rewrites the script with break, before
            # the serve point.
            php_extra = "rewrite ^/fc/index\\.php$ /fc/alt.php break;"
        elif shape == "drupal":
            client = "try_files $uri /fc/index.php?q=$uri&$args;"
        elif shape == "index":
            client = "index index.php;"
        elif shape == "header-keyed":
            http = f"""
    map $http_x_test_variant {var} {{
        b /fc/alt.php;
        default /fc/index.php;
    }}
"""
            client = f"try_files $uri {var}?$args;"
        elif shape == "ua-keyed":
            http = f"""
    map $http_user_agent {var} {{
        ~GPTBot /fc/bot.php;
        default /fc/index.php;
    }}
"""
            client = f"try_files $uri {var}?$args;"
        elif shape == "residual-env":
            # The same target for every request; the answer varies on a
            # FastCGI parameter a map sets (here, the script the responder
            # asks for).
            http = f"""
    map $http_x_test_variant {var} {{
        b /fc/alt.php;
        default /fc/index.php;
    }}
"""
            own_php = True
            extra.append(f"""
        location ~ \\.php$ {{
            root {root};
            {self._fastcgi(var)}
        }}""")
        elif shape == "first-pass-remap":
            # /fc/alt is answered from /fc/alt.php on the first pass:
            # try_files changes r->uri without a redirect.
            extra.append(f"""
        location = /fc/alt {{
            root {root};
            try_files /fc/alt.php =404;
            {self._fastcgi()}
        }}""")
        elif shape == "second-pass-remap":
            # The hop's own location answers from another script than the
            # one the hop named: try_files there changes r->uri after the
            # serve point.
            extra.append(f"""
        location = /fc/index.php {{
            root {root};
            try_files /fc/alt.php =404;
            {self._fastcgi()}
        }}""")
        elif shape == "recursive-error-page":
            client = f"recursive_error_pages on;\n            error_page 404 = {fallback};"
        elif shape == "error-page":
            client = f"error_page 404 =200 {fallback};"
        elif shape == "named-location":
            client = "try_files $uri @fc;"
            extra.append(f"""
        location @fc {{
            {self._fastcgi("/fc/index.php")}
        }}""")
        elif shape == "two-hop-rewrite":
            client = "rewrite ^/blog/(.*)$ /b2/$1 last;"
            extra.append(f"""
        location /b2/ {{
            root {root};
            {f"try_files $uri $uri/ {fallback};"}
        }}""")
        elif shape == "two-hop-try-files":
            client = "try_files $uri /b2/;"
            extra.append(f"""
        location /b2/ {{
            root {root};
            try_files $uri {fallback};
        }}""")
        elif shape == "x-accel":
            # The origin's answer to the client URL names an internal URI
            # (X-Accel-Redirect); that URI's location asks the responder,
            # which is never asked to redirect again.
            client = proxy
            extra.append(f"""
        location /fc-xa/ {{
            internal;
            fastcgi_ignore_headers X-Accel-Redirect;
            {self._fastcgi("/fc/index.php")}
        }}""")
        elif shape == "x-accel-named":
            # The same, to a named location.
            client = proxy
            extra.append(f"""
        location @fcxa {{
            fastcgi_ignore_headers X-Accel-Redirect;
            {self._fastcgi("/fc/index.php")}
        }}""")
        elif shape == "cookie-keyed":
            http = f"""
    map $cookie__ga {var} {{
        "" /fc/index.php;
        default /fc/alt.php;
    }}
"""
            client = f"try_files $uri {var}?$args;"
        elif shape == "geo-keyed":
            # The client address, as realip reads it from X-Forwarded-For
            # (the lane's requests all come from the loopback address).
            if ("ngx_http_realip_module" not in self.filters
                    and not self.realip_built_in):
                raise conf.ProviderUnsupported("nginx's realip module did not build")
            http = f"""
    set_real_ip_from 127.0.0.1;
    real_ip_header X-Forwarded-For;
    geo {var} {{
        default /fc/index.php;
        192.0.2.0/24 /fc/alt.php;
    }}
"""
            client = f"try_files $uri {var}?$args;"
        elif shape == "root-keyed":
            # Two document roots, chosen by a request header; both fall back
            # to the same /fc/index.php.
            other = root + "-b"
            os.makedirs(os.path.join(other, "fc"), exist_ok=True)
            for name in ("index.php", "alt.php"):
                with open(os.path.join(other, "fc", name), "w") as f:
                    f.write("")
            http = f"""
    map $http_x_test_variant {var} {{
        b {other};
        default {root};
    }}
"""
            root = var
        elif shape == "client-denied":
            extra.append(f"""
        location /blog/ {{
            root {root};
            deny all;
            {client}
        }}""")
        locations = [f"""
        location / {{
            root {root};
            {guard}
            {client}
        }}"""]
        if not own_php:
            locations.append(f"""
        location ~ \\.php$ {{
            root {root};
            {php_extra}
            fastcgi_split_path_info ^(.+\\.php)(/.*)$;
            {self._fastcgi()}
        }}""")
        locations += extra
        return http, locations

    def _serve_lines(self, vhost: dict, applied: Set[str]) -> List[str]:
        """The serve-cached-html knobs, the server's own body filters and
        compression, and the rewriter the adversarial origin's rows run."""
        lines: List[str] = []
        if "filters" in vhost:
            lines.append(f"pagespeed EnableFilters {','.join(vhost['filters'])};")
            # The host has no address; what the page refers to comes from the origin.
            lines.append(f'pagespeed MapOriginDomain "http://127.0.0.1:{self.origin_port}" '
                         f'"https://{ROW_HOST}";')
            applied.add("filters")
        if "policy_rules" in vhost:
            lines += [f"pagespeed DaemonHtmlCachePolicy {line};"
                      for line in vhost["policy_rules"]]
            applied.add("policy_rules")
        directives = (("serve_scope", "DaemonHtmlCacheServeScope", str),
                      ("max_age_s", "DaemonHtmlCacheMaxAge", int),
                      ("grace_s", "DaemonHtmlCacheGrace", int),
                      ("agent_default_max_age_s",
                       "DaemonHtmlCacheAgentDefaultMaxAge", int),
                      ("max_bytes", "DaemonHtmlMaxBytes", int),
                      ("credentialed", "DaemonHtmlCacheCredentialed", str))
        for knob, directive, kind in directives:
            if knob in vhost:
                lines.append(f"pagespeed {directive} {kind(vhost[knob])};")
                applied.add(knob)
        for knob, directive in (("ignore_cookies", "DaemonHtmlCacheIgnoreCookies"),
                                ("disable_rewrite_on_no_transform",
                                 "DisableRewriteOnNoTransform")):
            if knob in vhost:
                lines.append(f"pagespeed {directive} {'on' if vhost[knob] else 'off'};")
                applied.add(knob)
        if "ssi" in vhost:
            lines.append(f"ssi {'on' if vhost['ssi'] in (True, 'on') else 'off'};")
            applied.add("ssi")
        if "sub_filter" in vhost:
            if "ngx_http_sub_filter_module" not in self.filters:
                raise conf.ProviderUnsupported("nginx's sub filter did not build")
            frm, to = vhost["sub_filter"]
            lines += [f"sub_filter '{frm}' '{to}';", "sub_filter_once off;"]
            applied.add("sub_filter")
        if vhost.get("deflate"):
            # gzip for text/html (gzip covers it by default).
            lines += ["gzip on;", "gzip_min_length 1;"]
        if "deflate" in vhost:
            applied.add("deflate")
        if vhost.get("brotli"):
            raise conf.ProviderUnsupported("the lane nginx has no brotli module")
        if vhost.get("rewriter_declines"):
            # Pass-through HTML: no filter changes the page (PassThrough),
            # and with ModifyCachingHeaders off the module leaves the
            # origin's caching headers, its validators among them, on a miss.
            lines += ["pagespeed ModifyCachingHeaders off;"]
        if "rewriter_declines" in vhost:
            applied.add("rewriter_declines")
        pc = vhost.get("proxy_cache")
        if pc:
            # nginx's own cache in front of the origin. Its entries live one
            # second whatever the origin says, so a later request finds an
            # expired one: answered stale when the origin fails
            # (use_stale), or revalidated with the origin (revalidate). The
            # response says how nginx's cache answered it.
            lines += ["proxy_cache dhc_cache;",
                      f'proxy_cache_key "{self.fragment}$request_uri";',
                      "proxy_cache_valid 200 1s;",
                      "proxy_ignore_headers Cache-Control Expires;",
                      "add_header X-Cache-Status $upstream_cache_status always;"]
            if pc.get("use_stale"):
                lines.append("proxy_cache_use_stale error timeout http_500 updating;")
            if pc.get("background_update"):
                # The request that finds the entry expired is answered stale
                # while a subrequest updates it; one that comes while that
                # update is under way is answered UPDATING.
                lines.append("proxy_cache_background_update on;")
            if pc.get("revalidate"):
                lines.append("proxy_cache_revalidate on;")
            applied.add("proxy_cache")
        if vhost.get("proxy_unbuffered"):
            lines.append("proxy_buffering off;")
        if "proxy_unbuffered" in vhost:
            applied.add("proxy_unbuffered")
        so = vhost.get("subrequest_output")
        if so:
            if so not in ("add_after_body", "add_before_body"):
                raise conf.ProviderUnsupported(f"subrequest_output {so!r}")
            if "ngx_http_addition_filter_module" not in self.filters:
                raise conf.ProviderUnsupported("nginx's addition filter did not build")
            where = so[len("add_"):]
            lines.append(f"{so} /__dhc_{where};")
        if "subrequest_output" in vhost:
            applied.add("subrequest_output")
        return lines

    def _htpasswd(self) -> str:
        path = os.path.join(self.dir, f"htpasswd-{self.fragment}")
        with open(path, "w") as f:
            f.write(f"{HTPASSWD_USER[0]}:{{PLAIN}}{HTPASSWD_USER[1]}\n")
        return path

    def _protect_lines(self, vhost: dict, applied: Set[str]) -> Tuple[str, List[str]]:
        """Access control in front of the row's pages (location /): the
        protect op's variant, or the auth knob naming the whole server."""
        variant = self.protect_variant
        if isinstance(vhost.get("auth"), str):
            if vhost["auth"] != "valid-user":
                raise conf.ProviderUnsupported(f"auth {vhost['auth']!r}")
            variant = variant or "auth-basic"
            applied.add("auth")
        if variant is None:
            return "", []
        if variant == "auth-basic":
            return (f'auth_basic "lane";\n            auth_basic_user_file {self._htpasswd()};',
                    [])
        if variant == "auth-request":
            if "ngx_http_auth_request_module" not in self.filters and not self.auth_request_built_in:
                raise conf.ProviderUnsupported("nginx's auth_request module did not build")
            # An internal subrequest that denies every request.
            return ("auth_request /__dhc_auth;", ["""
        location = /__dhc_auth {
            internal;
            return 403;
        }"""])
        if variant == "deny":
            return ("allow 192.0.2.1;\n            deny all;", [])
        raise conf.ProviderUnsupported(f"no access-control variant {variant} on nginx")

    def _write_configs(self, live: Optional[dict]) -> Set[str]:
        applied: Set[str] = set()
        modules = [f"load_module {self.module};"]
        for name in LANE_FILTERS:
            if name in self.filters:
                modules.append(f"load_module {self.filters[name]};")
        for inst in self.instances.values():
            inst.generation += 1
            p = inst.ports
            row = ""
            catch_all = f"""
    server {{
        listen 127.0.0.1:{p['tls']} ssl default_server;
        listen 127.0.0.1:{p['plain']} default_server;
        server_name _;
        ssl_certificate {self.cert};
        ssl_certificate_key {self.key};
        return 404;
    }}
"""
            read_delay = ""
            if live is not None and live.get("vhost", {}).get("serve_read_delay_ms"):
                read_delay = (f"env {READ_DELAY_ENV}="
                              f"{int(live['vhost']['serve_read_delay_ms'])};\n")
            if live is not None:
                row, applied = self._row_server(inst, live)
                if live.get("vhost", {}).get("default_vhost"):
                    catch_all = ""
            text = f"""# The HTML cache conformance provider's nginx {inst.name}.
worker_processes 1;
pid {inst.pid_path};
error_log {inst.root}/logs/error.log info;
env LD_LIBRARY_PATH;
env {HOLD_ENV};
env {READ_HOLD_ENV};
env {RECORD_HITS_ENV};
env {FORBIDDEN_LINE_ENV};
{read_delay}{chr(10).join(modules)}

events {{
    worker_connections 256;
}}

http {{
    types {{
        text/html html;
    }}
    default_type application/octet-stream;
    # The pid of the worker that answered each request (process_ids).
    log_format dhc '$pid $request_method $uri';
    access_log {inst.root}/logs/access.log dhc;
    sendfile off;

    # nginx's own cache, for the rows that put it in front of the origin
    # (each keys its entries by its own fragment).
    proxy_cache_path {inst.root}/proxy_cache keys_zone=dhc_cache:1m;

    pagespeed AdminPath {ADMIN_PATH};
    pagespeed GlobalAdminPath {GLOBAL_ADMIN_PATH};
    pagespeed StatisticsPath /pagespeed_statistics;
    pagespeed GlobalStatisticsPath {GLOBAL_STATISTICS_PATH};
    pagespeed FileCachePath {self.cache_dir};
    pagespeed CacheFlushPollIntervalSec 1;
    pagespeed Statistics on;
    pagespeed LogDir {inst.root}/logs;
    pagespeed MessageBufferSize 100000;

    server {{
        listen 127.0.0.1:{p['probe']};
        server_name localhost;
        pagespeed on;
        pagespeed RewriteLevel PassThrough;
        location = /__dhc_probe {{
            add_header X-Dhc-Gen {inst.generation} always;
            return 204;
        }}
        location {GLOBAL_STATISTICS_PATH} {{ }}
    }}
{catch_all}{row}}}
"""
            with open(inst.conf_path, "w") as f:
                f.write(text)
            # What `nginx -t` decides on: the configuration less the row's
            # CacheFragment and the generation probe's answer, which are
            # names only.
            fragment = getattr(self, "fragment", "")
            inst.shape = (text.replace(fragment, "\0fragment\0") if fragment else text).replace(
                f"X-Dhc-Gen {inst.generation} always", "X-Dhc-Gen \0 always")
        return applied

    # ---- Provider

    def setup(self, row_id: str, live: dict, bodies: Dict[str, str]) -> Iterable[str]:
        # The purge set lives in the file cache path every row shares, and an
        # entry stored in the second of a purge counts as purged: a row that
        # starts within the second of the previous row's purge would see its
        # first store fenced by it. Start in the next second.
        last = getattr(self, "_last_purge_s", 0.0)
        if last:
            wait = int(last) + 1.05 - time.time()
            if wait > 0:
                time.sleep(wait)
            self._last_purge_s = 0.0
        self.row = live
        self.row_id = row_id
        self.setup_ms = int(time.time() * 1000)
        self.bodies = bodies
        self.mode = live.get("mode", "off")
        self.fragment = f"dhc-{next(self._row_seq)}-{row_id}"[:60]
        origin = live.get("origin", {})
        self.protect_variant = None
        self.uses_adversarial = "app" in origin
        if self.uses_adversarial:
            if origin.get("app") != "adversarial" or origin.get("kind") != "proxy":
                raise conf.ProviderUnsupported(
                    f"origin {origin!r}: nginx runs the adversarial origin behind proxy_pass")
            self.origin.reset(200, [], b"")
            self.adversarial.reset()
        else:
            self.origin.reset(origin.get("status", 200),
                              [tuple(h) for h in origin.get("headers", [])],
                              bodies[origin["body_ref"]].encode("utf-8"))
        applied = self._write_configs(live)
        # A page stored in the second in which the cache directory got its
        # table of integrity hashes, or earlier, is not used: a row whose
        # reload makes that table starts in the next second.
        cache_dir = self.flush_cache_dir if self._uses_flush_file(live) else self.cache_dir
        makes_table = not os.path.exists(os.path.join(cache_dir, "integrity-pins.v2"))
        self._reload_instances()
        if makes_table:
            time.sleep(int(time.time()) + 1.05 - time.time())
        for inst in self.instances.values():
            inst.sent = 0
            inst.purges = 0
            inst.log_offset = self._access_log_size(inst)
            inst.error_offset = self._error_log_size(inst)
        applied = set(applied)
        applied |= {f"origin.{k}" for k in origin}  # status, headers, body_ref, echo
        if "worker" in live:
            # The provider's worker runs in one state for every row: a row
            # that names one is checked against what the worker states.
            wrong = conf.worker_state_mismatches(
                live["worker"], volume_probe.worker_state(self.volume.lib, self.volume_path))
            if wrong:
                raise conf.ProviderUnsupported("; ".join(wrong))
            applied.add("worker")
        return applied

    def teardown(self) -> None:
        if os.environ.get("PAGESPEED_DHC_DEBUG"):
            # The row's HTML cache decision lines, for a reader of a failure.
            for inst in self.instances.values():
                d = os.path.join(inst.root, "logs", "daemon-html")
                for dirpath, _, files in os.walk(d):
                    for name in sorted(files):
                        since = getattr(self, "setup_ms", 0)
                        with open(os.path.join(dirpath, name), errors="replace") as f:
                            lines = []
                            for x in f:
                                try:
                                    if json.loads(x).get("ts_ms", 0) >= since:
                                        lines.append(x)
                                except ValueError:
                                    lines.append(x)
                        for line in lines[-40:]:
                            print(f"dhc decision {inst.name} {name}: {line.rstrip()}", flush=True)
        self.origin.reset(200, [], b"")
        self.adversarial.reset()
        self.reads_held = False
        for path in (self.hold_file, self.read_hold_file, self.record_hits_file,
                     self.forbidden_line_file):
            if os.path.exists(path):
                os.unlink(path)
        if self.worker_levels != (WORKER_GZIP_LEVEL, WORKER_BROTLI_LEVEL):
            self.restart_worker(WORKER_GZIP_LEVEL, WORKER_BROTLI_LEVEL)

    def _instance(self, process: Optional[str]) -> _Instance:
        if process is None:
            return self.instances["a"]
        if process not in self.instances:
            raise conf.ProviderUnsupported(f"no process {process!r}")
        return self.instances[process]

    def _send(self, inst: _Instance, method: str, path: str, host: str,
              headers: HeaderLines, tls: bool = True) -> conf.Response:
        if tls:
            ctx = ssl.create_default_context()
            ctx.check_hostname = False
            ctx.verify_mode = ssl.CERT_NONE
            c = http.client.HTTPSConnection("127.0.0.1", inst.ports["tls"], timeout=60,
                                            context=ctx)
        else:
            c = http.client.HTTPConnection("127.0.0.1", inst.ports["plain"], timeout=60)
        inst.sent += 1
        try:
            c.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
            c.putheader("Host", host)
            for name, value in headers:
                c.putheader(name, value)
            c.endheaders()
            r = c.getresponse()
            body = r.read()
            return conf.Response(r.status, list(r.getheaders()), body)
        finally:
            c.close()

    def _error_log_size(self, inst: _Instance) -> int:
        try:
            return os.path.getsize(os.path.join(inst.root, "logs", "error.log"))
        except OSError:
            return 0

    def decision_lines(self) -> List[str]:
        out: List[str] = []
        for inst in self.instances.values():
            d = os.path.join(inst.root, "logs", "daemon-html")
            for dirpath, _, files in os.walk(d):
                for name in sorted(files):
                    if name.endswith(".jsonl"):
                        with open(os.path.join(dirpath, name), errors="replace") as f:
                            out += f.read().splitlines()
        return out

    def log_lines(self) -> List[str]:
        out: List[str] = []
        for inst in self.instances.values():
            try:
                with open(os.path.join(inst.root, "logs", "error.log"), "rb") as f:
                    f.seek(getattr(inst, "error_offset", 0))
                    out += f.read().decode("latin-1").splitlines()
            except OSError:
                pass
        return out

    def _access_log_size(self, inst: _Instance) -> int:
        try:
            return os.path.getsize(os.path.join(inst.root, "logs", "access.log"))
        except OSError:
            return 0

    def _access_lines(self, inst: _Instance) -> List[Tuple[str, str, str]]:
        """(pid, method, uri) of the row's requests in the instance's access
        log: the generation probe and statistics reads left out."""
        try:
            with open(os.path.join(inst.root, "logs", "access.log"), "rb") as f:
                f.seek(inst.log_offset)
                data = f.read().decode("latin-1")
        except OSError:
            return []
        out = []
        for line in data.splitlines():
            parts = line.split(" ", 2)
            if len(parts) != 3 or parts[2] in ("/__dhc_probe", GLOBAL_STATISTICS_PATH):
                continue
            out.append((parts[0], parts[1], parts[2]))
        return out

    def held_requests(self) -> List[Tuple[str, str]]:
        if self.uses_adversarial:
            return [("GET", "/slow")] * self.adversarial.waiting("/slow")
        with self.origin.lock:
            return list(self.origin.holding)

    def process_ids(self) -> Dict[str, Set[str]]:
        """The worker pids in each instance's access log (one line per
        answered request, written in the log phase); waits until every
        request this provider sent the instance is there."""
        out: Dict[str, Set[str]] = {}
        purge: Set[str] = set()
        deadline = time.monotonic() + SETTLE_TIMEOUT_S
        for name, inst in self.instances.items():
            while True:
                lines = self._access_lines(inst)
                if len(lines) >= inst.sent:
                    break
                if time.monotonic() >= deadline:
                    raise conf.ProviderUnsupported(
                        f"nginx {name}: {inst.sent} requests sent, {len(lines)} logged")
                time.sleep(0.05)
            row = [pid for pid, method, uri in lines
                   if not (method == "PURGE" or uri.startswith(ADMIN_PATH)
                           or uri.startswith(GLOBAL_ADMIN_PATH))]
            if row:
                out[name] = set(row)
            purge |= {pid for pid, method, uri in lines
                      if method == "PURGE" or uri.startswith(ADMIN_PATH)
                      or uri.startswith(GLOBAL_ADMIN_PATH)}
        if purge:
            out["purge"] = purge
        return out

    def request(self, method: str, path: str, host: Optional[str], headers: HeaderLines,
                process: Optional[str] = None) -> conf.Response:
        return self._send(self._instance(process), method, path, host or ROW_HOST, headers)

    def _fail_on_crashed_worker(self, inst: _Instance) -> None:
        """Fails when the instance's error log records a worker that exited on
        a signal."""
        path = os.path.join(inst.root, "logs", "error.log")
        try:
            with open(path, errors="replace") as f:
                crashed = [line.strip() for line in f if "exited on signal" in line]
        except OSError:
            return
        if crashed:
            raise AssertionError(f"nginx {inst.name}: a worker crashed: {crashed[-1]}")

    def _stats(self, inst: _Instance) -> Dict[str, int]:
        return parse_statistics(self._global_statistics(inst, GLOBAL_STATISTICS_PATH))

    def _global_statistics(self, inst: _Instance, target: str) -> str:
        # A worker of the previous generation that is closing after a reload
        # may drop a connection it had accepted; that is transport, so the
        # read is retried a few times (an assertion never is).
        for attempt in range(5):
            c = http.client.HTTPConnection("127.0.0.1", inst.ports["probe"], timeout=30)
            try:
                c.request("GET", target, headers={"Host": "localhost"})
                r = c.getresponse()
                text = r.read().decode("utf-8", "replace")
                break
            except (http.client.RemoteDisconnected, ConnectionResetError):
                # A dropped connection is only transport when no worker died:
                # a crash is never retried away.
                self._fail_on_crashed_worker(inst)
                if attempt == 4:
                    raise
                time.sleep(0.2)
            finally:
                c.close()
        if r.status != 200:
            raise conf.ProviderUnsupported(f"global statistics of {inst.name}: {r.status}")
        return text

    def commits(self) -> Dict[str, Tuple[int, int]]:
        """(posted, finished) per instance."""
        out = {}
        for name, inst in self.instances.items():
            s = self._stats(inst)
            out[name] = (s.get(POSTED, 0), s.get(FINISHED, 0))
        return out

    def _pending(self) -> Dict[str, Tuple[int, int, int, int]]:
        """(commits posted, finished, reads posted, finished) per instance."""
        out = {}
        for name, inst in self.instances.items():
            st = self._stats(inst)
            out[name] = (st.get(POSTED, 0), st.get(FINISHED, 0), st.get(READS_POSTED, 0),
                         st.get(READS_FINISHED, 0))
        return out

    def settle(self) -> None:
        deadline = time.monotonic() + SETTLE_TIMEOUT_S
        while True:
            state = self._pending()
            if all(c_posted == c_finished and (self.reads_held or r_posted == r_finished)
                   for c_posted, c_finished, r_posted, r_finished in state.values()):
                return
            if time.monotonic() >= deadline:
                raise conf.ProviderUnsupported(
                    f"commits or stored-page reads never finished (commits posted, finished, "
                    f"reads posted, finished): {state}")
            time.sleep(0.05)

    # ---- serving stored pages

    def serve_reads_pending(self) -> int:
        return sum(r_posted - r_finished for _, _, r_posted, r_finished in self._pending().values())

    def _seam(self, path: str, on: bool) -> None:
        if on:
            with open(path, "w"):
                pass
        elif os.path.exists(path):
            os.unlink(path)

    def hold_serve_reads(self, on: bool) -> None:
        self.reads_held = on
        self._seam(self.read_hold_file, on)

    def plant_forbidden_line(self, present: bool) -> None:
        self._seam(self.forbidden_line_file, present)

    def write_hit_path_trip(self) -> None:
        """The record of daemon_html_breaker.cc for the row's site beside the
        volume: generation 0, state 1 (hit path), counter 3
        (daemon_html_hit_recorded), the trip time, FNV-1a 64 over the bytes
        before it; written under the exclusive lock on the byte at 1 << 30,
        as the server's processes write it."""
        path = f"{self.volume_path}.html-trip.{hashlib.sha256(self.fragment.encode()).hexdigest()}"
        body = "pshb1 %020d %01d %02d %020d " % (0, 1, 3, int(time.time()))
        h = 14695981039346656037
        for c in body.encode():
            h = ((h ^ c) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        rec = (body + "%016x\n" % h).encode()
        fd = os.open(path, os.O_RDWR | os.O_CREAT | os.O_NOFOLLOW, 0o660)
        try:
            fcntl.lockf(fd, fcntl.LOCK_EX, 1, 1 << 30, os.SEEK_SET)
            try:
                os.pwrite(fd, rec, 0)
                os.ftruncate(fd, len(rec))
                os.fsync(fd)
            finally:
                fcntl.lockf(fd, fcntl.LOCK_UN, 1, 1 << 30, os.SEEK_SET)
        finally:
            os.close(fd)

    def protect(self, variant: str) -> None:
        self.protect_variant = variant
        self._reload()

    def set_vhost(self, knobs: Dict[str, object]) -> None:
        row = dict(self.row)
        row["vhost"] = dict(row.get("vhost", {}), **knobs)
        self.row = row
        applied = self._write_configs(row)
        missing = set(knobs) - applied
        if missing:
            raise conf.ProviderUnsupported(f"vhost knobs not applied: {sorted(missing)}")
        self._reload_instances()

    def origin_fail(self, path: str, status: int) -> None:
        if not self.uses_adversarial:
            raise conf.ProviderUnsupported("origin_fail needs the adversarial origin")
        self.adversarial.fail(path, status)

    def release_slow(self, sticky: bool) -> None:
        if not self.uses_adversarial:
            raise conf.ProviderUnsupported("release_slow needs the adversarial origin")
        self.adversarial.release_slow(sticky)

    def request_aborted(self, method: str, path: str, host: Optional[str],
                        headers: HeaderLines, after_ms: int,
                        process: Optional[str] = None) -> bool:
        """Holds stored-page reads, sends the request over TLS, waits until
        its read is pending (the server's own counters) and after_ms, closes
        the connection, lets the read go and settles."""
        inst = self._instance(process)
        ctx = ssl.create_default_context()
        ctx.check_hostname = False
        ctx.verify_mode = ssl.CERT_NONE
        self.hold_serve_reads(True)
        sock = None
        try:
            raw = socket.create_connection(("127.0.0.1", inst.ports["tls"]), timeout=30)
            sock = ctx.wrap_socket(raw, server_hostname=host or ROW_HOST)
            lines = [f"{method} {path} HTTP/1.1", f"Host: {host or ROW_HOST}"]
            lines += [f"{n}: {v}" for n, v in headers]
            sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode("latin-1"))
            inst.sent += 1
            sent = time.monotonic()
            deadline = sent + conf.READ_PENDING_TIMEOUT_S
            while self.serve_reads_pending() < 1:
                if time.monotonic() >= deadline:
                    raise conf.ProviderUnsupported(
                        "no stored-page read became pending for the request")
                time.sleep(0.02)
            left = after_ms / 1000.0 - (time.monotonic() - sent)
            if left > 0:
                time.sleep(left)
            sock.setblocking(False)
            try:
                answered = bool(sock.recv(1))
            except (ssl.SSLWantReadError, BlockingIOError):
                answered = False
            held_before = self.adversarial.waiting("/slow") if self.uses_adversarial else 0
            # Close without a TLS close_notify exchange: the client is gone.
            sock.shutdown(socket.SHUT_RDWR)
            if self.row.get("vhost", {}).get("post_action"):
                # The interleaving the row is for: nginx sees the close and
                # finalizes the request, which starts its post_action (held at
                # the origin), all while the stored-page read is still held.
                deadline = time.monotonic() + conf.READ_PENDING_TIMEOUT_S
                while self.adversarial.waiting("/slow") <= held_before:
                    if time.monotonic() >= deadline:
                        raise AssertionError(
                            "the post_action request never reached the origin while the "
                            "stored-page read was held")
                    time.sleep(0.02)
                if self.serve_reads_pending() < 1:
                    raise AssertionError("the stored-page read was no longer pending when "
                                         "the post_action request reached the origin")
        finally:
            if sock is not None:
                sock.close()
            self.hold_serve_reads(False)
        self.settle()
        for i in self.instances.values():
            self._fail_on_crashed_worker(i)
        return not answered

    def rearm_breaker(self) -> None:
        # The trip is re-armed by name once process a's record holds it: a
        # trip record written beside the volume raises the process at its
        # next request but is adopted into its record at the next breaker
        # tick, and a process's own trip is written later still (conf.
        # breaker_rearm_target). The answer must say it re-armed.
        deadline = time.monotonic() + 10
        while True:
            r = self._send(self.instances["a"], "GET", ADMIN_BREAKER, ROW_HOST, [])
            if r.status != 200:
                raise conf.ProviderUnsupported(
                    f"GET {ADMIN_BREAKER}: {r.status} {r.body[:200]!r}")
            status = json.loads(r.body)
            rearm = conf.breaker_rearm_target(status)
            if rearm is not None:
                break
            if time.monotonic() > deadline:
                raise conf.ProviderUnsupported(
                    f"the breaker record never showed a trip: {status!r}")
            time.sleep(0.2)
        r = self._send(self.instances["a"], "POST", f"{ADMIN_BREAKER}?rearm={rearm}", ROW_HOST,
                       [("X-Requested-With", "XMLHttpRequest"), ("Content-Length", "0")])
        failure = conf.rearm_answer_failure(rearm, r.status, r.body)
        if failure is not None:
            raise conf.ProviderUnsupported(failure)

    def counters(self) -> Dict[str, int]:
        total: Dict[str, int] = {}
        for inst in self.instances.values():
            for name, value in self._stats(inst).items():
                if name.startswith(("daemon_", "integrity_")):
                    total[name] = total.get(name, 0) + value
        return total

    def latency_histograms(self) -> Dict[str, int]:
        # The global statistics' histograms (the JSON the admin histograms
        # page serves, which leaves out a histogram with no samples), summed
        # over the instances as counters() sums their counters: the same
        # statistics, so the samples compare with the agent-class counters.
        total: Dict[str, int] = {}
        for inst in self.instances.values():
            text = self._global_statistics(inst, f"{GLOBAL_STATISTICS_PATH}?histograms")
            for h in json.loads(text)["histograms"]:
                if h["name"].startswith("daemon_html_latency_"):
                    total[h["name"]] = total.get(h["name"], 0) + int(h["count"])
        return total

    def origin_requests(self) -> List[HeaderLines]:
        if self.uses_adversarial:
            return self.adversarial.requests()
        with self.origin.lock:
            return [list(r) for r in self.origin.requests]

    def _key(self, path: str, host: Optional[str]) -> Tuple[bytes, bytes, bytes, bytes]:
        # The C API's key: the request path (query kept) in the keyspace of
        # (hostname without port, scheme, site).
        h = (host or ROW_HOST).lower()
        hostname = h.rsplit(":", 1)[0] if ":" in h and not h.startswith("[") else h
        site = hashlib.sha256(self.fragment.encode()).hexdigest()
        return (path.encode(), hostname.encode(), b"https", site.encode())

    def stored_entry(self, path: str, host: Optional[str]) -> Optional[conf.StoredEntry]:
        return self.volume.stored_entry(self._key(path, host))

    def markdown_ready(self, path: str, host: Optional[str]) -> bool:
        return self.volume.markdown_ready(self._key(path, host))

    def parent_stale(self, path: str, host: Optional[str]) -> bool:
        return self.volume.parent_stale(self._key(path, host))

    def coded_ready(self, path: str, host: Optional[str], codings: List[str]) -> bool:
        return self.volume.coded_ready(self._key(path, host), codings)

    def restart_worker(self, gzip_level: int, brotli_level: int) -> None:
        """The worker this provider started, stopped and started again on the
        same volume with these levels."""
        worker = getattr(self, "_worker", None)
        if worker is not None and worker.poll() is None and _pid_is(worker.pid, "factory_worker"):
            worker.terminate()
            try:
                worker.wait(10)
            except subprocess.TimeoutExpired:
                worker.kill()
                worker.wait(10)
        self._start_worker(fresh=False, levels=(gzip_level, brotli_level))
        # Every server process reads the restarted worker's state anew.
        if getattr(self, "row", None) is not None:
            self._reload()

    def _admin_post(self, target: str) -> None:
        r = self._send(self.instances["a"], "POST", target, ROW_HOST,
                       [("X-Requested-With", "XMLHttpRequest"), ("Content-Length", "0")])
        if r.status != 200:
            raise conf.ProviderUnsupported(f"POST {target}: {r.status} {r.body[:200]!r}")

    def purge_url(self, url: str, form: str) -> None:
        self._last_purge_s = time.time()
        parts = urlsplit(url)
        if parts.scheme:
            absolute = url
            tls = parts.scheme == "https"
            host = parts.netloc
            path = parts.path + (f"?{parts.query}" if parts.query else "")
        else:
            absolute = f"https://{ROW_HOST}{url}"
            tls, host, path = True, ROW_HOST, url
        if form == "PURGE":
            r = self._send(self.instances["a"], "PURGE", path, host, [], tls=tls)
            if r.status != 200:
                raise conf.ProviderUnsupported(f"PURGE {url}: {r.status} {r.body[:200]!r}")
        elif form == "query":
            self._admin_post(f"{ADMIN_PATH}/cache?purge={quote(absolute, safe='')}")
        else:
            raise conf.ProviderUnsupported(f"purge form {form!r}")
        self._last_purge_s = time.time()

    def purge_global(self, via: str) -> None:
        self._last_purge_s = time.time()
        if via == "admin":
            self._admin_post(f"{GLOBAL_ADMIN_PATH}/cache?purge=*")
        elif via == "flush_file":
            path = os.path.join(self.flush_cache_dir, "cache.flush")
            with open(path, "a"):
                pass
            now = time.time()
            os.utime(path, (now, now))
        else:
            raise conf.ProviderUnsupported(f"global purge via {via!r}")
        self._last_purge_s = time.time()

    def set_origin_body(self, body: str) -> None:
        if self.uses_adversarial:
            raise conf.ProviderUnsupported("the adversarial origin has no row body")
        with self.origin.lock:
            self.origin.body = body.encode("utf-8")

    def hold_origin(self) -> None:
        if self.uses_adversarial:
            raise conf.ProviderUnsupported("the adversarial origin holds /slow instead")
        with self.origin.lock:
            self.origin.hold_next = True

    def release_origin(self) -> None:
        with self.origin.lock:
            held, self.origin.held = self.origin.held, []
            self.origin.hold_next = False
        for e in held:
            e.set()

    def set_mode(self, mode: str) -> None:
        self.mode = mode
        self._reload()

    # ---- for the held-commit test

    def hold_commits(self, on: bool) -> None:
        if on:
            with open(self.hold_file, "w"):
                pass
        elif os.path.exists(self.hold_file):
            os.unlink(self.hold_file)


_PROVIDER: Optional[NginxProvider] = None


def make_provider(server_config) -> NginxProvider:
    """One provider (and one set of servers) per test process."""
    global _PROVIDER
    if _PROVIDER is None:
        _PROVIDER = NginxProvider()
    return _PROVIDER
