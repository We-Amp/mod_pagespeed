# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Live runner core for the HTML cache conformance cases.

test/system/daemon_html/conformance_cases.json holds the `live` rows: what a
server port sends for a sequence of requests against a configured origin.
This module loads them, drives their steps and checks every expectation,
including exact header line counts. It knows nothing about any server: a
lane implements `Provider` (configure a virtual host and origin for a row,
send a request, read the volume, read the counters, run the row's purge and
origin operations) and hands it to `run_row`.

The only skip is a row whose `ports` list leaves the provider's port out
(`skip_reason`). Anything else a provider cannot do is a failure, never a
skip: `ProviderUnsupported` raised from a provider becomes a failure of the
row. The Apache lane is the reference lane and allows no skip at all: the
rows for other ports are not collected there (`lane_rows`), and a lane that
skips a row it should run fails the run (`skip_violations`).

The rows for serving cached HTML add an origin, the adversarial origin app
(`origin: {"app": "adversarial", "kind": ...}`; daemon_html_adversarial),
and ops of their own (daemon_html_m2_ops): the origin's request count around
a step (`origin_requests_delta`), the hit-versus-miss differential with its
bounded mask (`hit_vs_miss`), the token-binding matrix (`token_binding`) and
the agent class of one request (`agent_class_once`).

Retries: a provider may retry what is transport or setup (a reload that has
not taken effect yet, a statistics read a closing worker dropped), never a
request a row asserts on. A row that waits (`wait_markdown`, a `window`)
waits for a stated deadline and fails at it.
"""

import abc
import copy
import ctypes
import ctypes.util
import gzip
import http.client
import importlib
import json
import os
import threading
import time
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, List, Optional, Set, Tuple

from pagespeed_test_framework import daemon_html_m2_ops as m2

HeaderLines = List[Tuple[str, str]]

CASES_PATH = os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
    "daemon_html",
    "conformance_cases.json",
)

PORTS = ("apache", "nginx", "iis")

# The ports whose lane ships a provider, as the module
# pagespeed_test_framework.daemon_html_provider_<port> with
# make_provider(server_config). A lane outside this set skips every row; a
# lane in it fails when its provider cannot be imported. The change that
# adds a lane's provider adds its port here.
PROVIDER_PORTS = frozenset(["apache", "nginx", "iis"])

# Expect keys a background step may carry: what its own response shows. Its
# expectations are checked after the next step ran, so volume, counter and
# origin state could belong to that later step.
BACKGROUND_EXPECT_KEYS = frozenset(
    [
        "status",
        "content_type",
        "headers_exact",
        "headers_only",
        "headers_absent",
        "body_ref",
        "body_bytes",
        "body_contains",
        "length_matches_body",
    ]
)

# The server core's transport lines, allowed beside headers_exact under
# headers_only.
TRANSPORT_LINES = frozenset(
    ["date", "server", "connection", "keep-alive", "transfer-encoding"]
)

# Lines a differential comparison leaves out: each response has its own.
VOLATILE_LINES = frozenset(["date"])

LIVE_KEYS = frozenset(["mode", "agent_optimize", "worker", "vhost", "origin", "steps"])
VHOST_KNOBS = frozenset(
    [
        "header_add",
        "header_always",
        "header_early",
        "expires",
        "auth",
        "alias",
        "default_vhost",
        "in_place",
        "pagespeed_off_location",
        "compress_markdown",
        "third_party_filter",
        "merge_slashes",
        "poll_interval_s",
        "respect_xfp",
        "chained_module_origin",
        "named_location",
        "proxy_hide",
        "trailer",
        # nginx: `gunzip on` (a gzip response is inflated for a client that
        # does not accept gzip).
        "gunzip",
        # nginx: the page reaches the origin only through `error_page`: the
        # static handler answers 404 and `error_page 404 = @app` re-routes
        # the request to the proxy (the response says so with
        # X-Lane-Rerouted: error_page).
        "error_page",
        # DaemonHtmlCacheCredentialed (the token-binding op sets it).
        "credentialed",
        # Apache: static pages reached through a server-level rewrite,
        # FallbackResource or DirectoryIndex (the provider names the shapes).
        "front_controller",
        # DaemonHtmlCacheServeScope (agents | all), DaemonHtmlCacheMaxAge in
        # seconds, DaemonHtmlCacheIgnoreCookies (true | false).
        "serve_scope",
        "max_age_s",
        "ignore_cookies",
        # The server's own body filters after the module's: SSI ("on") and a
        # substitution ([from, to], every occurrence).
        "ssi",
        "sub_filter",
        # The server's compression for text/html (true).
        "compress_html",
        # A TLS-terminating front in front of the row's server, which reaches
        # it over plain HTTP with X-Forwarded-Proto set to the front's scheme.
        "tls_front",
        # DisableRewriteOnNoTransform (true | false).
        "disable_rewrite_on_no_transform",
        # Pass-through HTML: the rewriter changes neither the row's pages nor
        # their caching headers, so a miss carries the origin's validators
        # (nginx: no filter and ModifyCachingHeaders off).
        "rewriter_declines",
        # Every stored-page read waits this many ms (the load rows' slow
        # disk; a port's test seam).
        "serve_read_delay_ms",
        # A location answering 204 that the rewriter never touches, at
        # /__probe (the load rows' latency probe).
        "probe_204",
    ]
)
ORIGIN_KEYS = frozenset(
    ["status", "headers", "body_ref", "echo_conditionals", "truncate_body"]
)
# The adversarial origin (test/system/daemon_html/adversarial_origin.py)
# instead of a fixed response: {"app": "adversarial", "kind": one of
# ORIGIN_KINDS}; the request paths name its endpoints.
ADVERSARIAL_ORIGIN_KEYS = frozenset(["app", "kind"])
ORIGIN_KINDS = frozenset(["static", "cgi", "proxy"])
STEP_KEYS = frozenset(["request", "pre", "process", "background", "expect", "window",
                       # The client closes the connection once the server has
                       # started on the request (a positive signal of the
                       # provider's), and no sooner than this many ms after
                       # sending it; the step expects client_aborted and
                       # nothing else.
                       "abort_after_ms"])
# A window step (see RowRunner._run_window): after its purge, the same
# request is sent to one named process every `every_s` seconds for
# `observe_s` seconds. A response matching `stale` is the pre-purge entry; it
# may appear only while the request is sent within `stale_max_s` (the poll
# interval of the row's server) plus `margin_s` of the purge, and never after
# a response that did not match it. Every other response must meet `expect`.
WINDOW_KEYS = frozenset(["stale_max_s", "margin_s", "observe_s", "every_s", "stale"])
WINDOW_STALE_KEYS = frozenset(["content_type"])
PURGE_OPS = frozenset(["purge_url", "purge_global"])
# The window records of the rows run in this process (the lane's test
# module appends them; conftest prints them in the terminal summary).
WINDOW_LOG: List[dict] = []
REQUEST_KEYS = frozenset(["method", "path", "host", "headers"])
OPS = frozenset(
    [
        "purge_url",
        "purge_global",
        "wait_markdown",
        "sleep_s",
        "origin_set",
        "hold_origin",
        "release_origin",
        "set_mode",
        "wait_origin_held",
        # The coded copies of the step request's Markdown copy are stored
        # ({codings, timeout_s}), and the worker restarted on its volume with
        # other compression levels ({gzip_level, brotli_level}).
        "wait_coded",
        "restart_worker",
        # The adversarial origin's knobs: GET {path} answers {status} (0
        # clears it); held /slow requests go ({sticky}: later ones too).
        "origin_fail",
        "release_slow",
        # Vhost knobs changed for the rest of the row ({knob: value}).
        "set_vhost",
        # Access control added to the row's paths for the rest of the row
        # ({variant}: one of PROTECT_VARIANTS), the server's own paths left
        # open.
        "protect",
        # The server's queue of pending stored-page reads filled to its
        # capacity with the step's request, so the step's own request finds
        # it full ({}); see RowRunner._run_step.
        "fill_read_queue",
        # The ports' system-test seams for the circuit breaker ({on}): a
        # hit's header block reads as also carrying a line a hit never
        # carries (forbidden_line), or every hit also starts a recording
        # (record_hits).
        "forbidden_line",
        "record_hits",
        # The row's site's circuit breaker re-armed through the admin
        # endpoint, naming the generation and trip time it shows ({}).
        "rearm_breaker",
        # Sleep until the step's stored page is {s} whole seconds old by the
        # wall clock (Provider.stored_at; the server stores whole seconds),
        # so an Age the server computes is exactly s.
        "sleep_until_age",
    ]
)
# protect {variant}: what access control the server puts in front of the
# row's paths. A port runs the variants it has (nginx auth-basic,
# auth-request, deny; Apache require-valid-user, require-ip; IIS
# iis-authorization) and fails a row naming another.
PROTECT_VARIANTS = frozenset(["auth-basic", "auth-request", "deny", "require-valid-user",
                              "require-ip", "iis-authorization"])
# How long the runner waits for the server to show a held read pending.
READ_PENDING_TIMEOUT_S = 20.0
# The codings wait_coded names.
CODINGS = frozenset(["br", "gzip"])
EXPECT_KEYS = frozenset(
    [
        "status",
        "content_type",
        "headers_exact",
        "headers_only",
        "headers_absent",
        "stored",
        "stored_lifetime_s",
        "sidecar_absent",
        "body_ref",
        "body_bytes",
        "body_contains",
        "length_matches_body",
        "origin_saw",
        "origin_saw_absent",
        "counter_delta",
        "differential",
        # The body, decoded by its one Content-Encoding (none, gzip or br),
        # equals the body of an earlier step (its index); a header line equals
        # the same line of an earlier step ({name: index}).
        "decoded_equals_step",
        "header_equals_step",
        # How many requests the origin received for the step
        # (origin_requests()).
        "origin_requests_delta",
        # The step's request was classified once, as "c1", "c3" or "c4": that
        # class counter moved by one around the request, the others by
        # nothing (daemon_html_m2_ops.agent_class_once_failures).
        "agent_class_once",
        # The step's request, forced to a miss and then a hit {pairs} times,
        # held to the hit-versus-miss rule with a mask bounded by {max_spans,
        # max_span_bytes} (daemon_html_m2_ops.hit_vs_miss).
        "hit_vs_miss",
        # The token-binding matrix (daemon_html_m2_ops.token_binding).
        "token_binding",
        # The step's request was answered from the stored page (true): the
        # served-page counter (daemon_html_served_html, summed over the
        # server's processes) moved by exactly one around the request, the
        # origin received nothing for it and the status is 200; or it was not
        # (false): that counter did not move.
        "hit",
        # The status is one of these.
        "status_in",
        # Exactly one Age line, a whole number of seconds of at least this.
        "age_at_least",
        # The module's rewriter ran on the response: the provider's rewriter
        # mark (Provider.rewriter_mark) is in the decoded body and the
        # unrewritten form is not.
        "rewriter_visible",
        # The storing miss: the latest earlier step of the row for the same
        # path whose expect names stored: true, and the response that stored
        # the entry. body_equals_miss: the decoded body equals the storing
        # miss's decoded body byte for byte (a hit replays the stored bytes
        # through the same rewriter, so nothing may differ).
        # header_multiset_equals_miss: the hit-versus-miss header rule
        # (daemon_html_m2_ops.header_failures) against the storing miss.
        # expires_equals_storing_miss: the hit's Expires lines equal the
        # storing miss's, in order (none on either where the rewriter
        # rewrites the caching headers, as ModifyCachingHeaders does by
        # default).
        "body_equals_miss",
        "header_multiset_equals_miss",
        "expires_equals_storing_miss",
        # {contains, count}: the server's log lines since the row's setup
        # (every process) that contain the text number exactly count, read
        # at this step.
        "log_count",
        # The body's credential-hash field is the one the origin mints for
        # this identity of daemon_html_m2_ops.IDENTITIES.
        "body_cred_identity",
        # With abort_after_ms: the client closed the connection before any
        # byte of an answer arrived.
        "client_aborted",
    ]
)
# The expect keys that run an op of their own instead of the step's one
# request; a step that names one names nothing else.
OP_EXPECT_KEYS = frozenset(["hit_vs_miss", "token_binding"])
HIT_VS_MISS_KEYS = frozenset(["pairs", "max_spans", "max_span_bytes"])
TOKEN_BINDING_KEYS = frozenset(
    ["paths", "identities", "credentialed", "anonymous_class", "allowed"])
# `tokens`: the line is that comma-separated list, in order, names compared
# case-insensitively and whitespace around a comma ignored (a server may join
# list tokens with "," alone: RFC 9110 5.6.1).
HEADER_EXPECT_KEYS = frozenset(["count", "value", "contains", "tokens"])
MODES = frozenset(["off", "report-only", "serve-variants", "serve-cached-html"])

# The mode the mode audit reruns the serve-variants Markdown rows in
# (mode_audit_rows).
AUDIT_MODE = "serve-cached-html"

MARKDOWN_ETAG = "$markdown_etag"

# The served-page counter `hit` reads.
SERVED_HTML = "daemon_html_served_html"


@dataclass
class Response:
    """One response as the client received it."""

    status: int
    # Every header line, in order, as received.
    headers: HeaderLines
    body: bytes = b""

    def lines(self, name: str) -> List[str]:
        return [v for n, v in self.headers if n.lower() == name.lower()]


@dataclass
class StoredEntry:
    """The volume's original entry for a URL, read by exact id."""

    lifetime_s: int
    # The stored header block's lines; None when the entry has none.
    sidecar: Optional[HeaderLines] = None


class ProviderUnsupported(Exception):
    """A provider cannot do what a row asks. The row fails; it is never
    skipped."""


class Provider(abc.ABC):
    """One server lane, as the conformance runner drives it.

    A provider is set up once per row (`setup`) and torn down after it
    (`teardown`), whatever the outcome. Requests name a path and, optionally,
    a host; the provider sends them to the row's virtual host on its own
    port. Every method may raise ProviderUnsupported.

    The runner calls `settle` before every read of the volume, the counters
    or the origin's request log, and before the counter snapshot a step
    starts with.
    """

    #: The port this provider serves: one of PORTS.
    port: str = ""

    @abc.abstractmethod
    def setup(self, row_id: str, live: dict, bodies: Dict[str, str]) -> Iterable[str]:
        """Configure the row's mode, agent_optimize, worker state, vhost
        knobs and origin (status, headers, body from `bodies`, whether it
        echoes the conditionals it receives), on a volume holding nothing
        for the row's URLs.

        Returns the names of everything it applied: "mode",
        "agent_optimize", "worker", each vhost knob by its name and each
        origin key as "origin.<key>". The row fails when a key it uses is
        not in that set (`required_keys`), so a knob a provider does not
        implement can never turn a row into a plainer one that passes."""

    @abc.abstractmethod
    def settle(self) -> None:
        """Return only once every commit, notification and purge removal the
        server started for requests already answered has finished. The
        provider proves it with a positive signal (for example the server's
        in-flight commit gauge reaching zero, or a commit counter reaching
        the number of responses it recorded), never with a fixed sleep. On
        every port the commit runs after the client has the response, so a
        read without this can see a page that will be stored as absent."""

    @abc.abstractmethod
    def teardown(self) -> None:
        """Undo setup: release a held origin, restore the configuration."""

    @abc.abstractmethod
    def request(
        self,
        method: str,
        path: str,
        host: Optional[str],
        headers: HeaderLines,
        process: Optional[str] = None,
    ) -> Response:
        """Send one request and return what the client received.

        `path` goes on the request line byte for byte: no client
        normalisation of `//`, `%2F`, dot segments or anything else. The
        returned headers are one (name, value) pair per line as received,
        never merged: two Cache-Control lines are two pairs (many clients
        fold repeated fields into one; `send_raw` does not). `headers` are
        sent as given, one line each.

        `process` names the server process to send it to; None is any. Only
        the cross-process rows set it. A provider that cannot pin a process
        raises ProviderUnsupported, which fails those rows on that lane."""

    @abc.abstractmethod
    def stored_entry(self, path: str, host: Optional[str]) -> Optional[StoredEntry]:
        """The volume's original entry for the request URL, or None."""

    @abc.abstractmethod
    def counters(self) -> Dict[str, int]:
        """The module's daemon_* counters, summed over the server's
        processes."""

    @abc.abstractmethod
    def origin_requests(self) -> List[HeaderLines]:
        """The header lines of every request the origin received since
        setup, in order."""

    @abc.abstractmethod
    def markdown_ready(self, path: str, host: Optional[str]) -> bool:
        """Whether the URL's Markdown copy is servable now. A probe that
        changes nothing the row asserts (no counter a row reads, no
        store)."""

    def parent_stale(self, path: str, host: Optional[str]) -> bool:
        """Whether the URL's stored page is present and past its lifetime
        now, by the same freshness rule markdown_ready applies. A read only.
        A stale page is never stored again without a request through the
        server, so its Markdown copy cannot become servable while the
        runner waits. A provider that cannot tell answers False, and the
        wait runs to its timeout."""
        return False

    def coded_ready(self, path: str, host: Optional[str], codings: List[str]) -> bool:
        """Whether the volume holds a coded copy ("br", "gzip") of the URL's
        Markdown copy, with bytes, for every coding named. A read only."""
        raise ProviderUnsupported("no coded-copy probe")

    def restart_worker(self, gzip_level: int, brotli_level: int) -> None:
        """Restart the optimizer worker on the same volume with these
        compression levels (0 disables a coding), then reload the row's
        server so every server process reads the worker's new state; return
        once both serve again. The provider restores the default levels at
        teardown. Counters may restart with the server: a step asserting a
        counter delta does not restart the worker in its own pre ops."""
        raise ProviderUnsupported("cannot restart the worker")

    # ---- the adversarial origin (rows whose origin is {"app": "adversarial"})
    #
    # setup() starts the app behind the row's virtual host, in the row's
    # origin kind (static, cgi or proxy; daemon_html_adversarial has the
    # app, its knobs and the Apache kinds), and origin_requests() returns
    # what the app received. These knobs reach the running app.

    def origin_fail(self, path: str, status: int) -> None:
        """The app answers GET `path` with `status` from now on (0 clears
        it)."""
        raise ProviderUnsupported("no adversarial origin")

    def release_slow(self, sticky: bool) -> None:
        """The app lets every held /slow request go; `sticky` answers later
        ones at once."""
        raise ProviderUnsupported("no adversarial origin")

    def set_vhost(self, knobs: Dict[str, object]) -> None:
        """Change these vhost knobs (the row's others unchanged) for the rest
        of the row, and return once every server process serves them."""
        raise ProviderUnsupported("cannot change vhost knobs within a row")

    # ---- serving stored pages (rows in serve-cached-html)

    #: (marked, unmarked): bytes the module's rewriter, as the provider
    #: configures it for the adversarial origin, puts into every page it
    #: rewrites, and the origin's own bytes it replaces (rewriter_visible).
    rewriter_mark: Optional[Tuple[bytes, bytes]] = None

    #: How many stored-page reads one server process holds pending before it
    #: turns the next away (fill_read_queue); 0 when the port has no queue.
    read_queue_capacity: int = 0

    def protect(self, variant: str) -> None:
        """Put access control of this variant (PROTECT_VARIANTS) in front of
        the row's paths for the rest of the row, and return once every
        server process serves it."""
        raise ProviderUnsupported(f"no access-control variant {variant}")

    def hold_serve_reads(self, on: bool) -> None:
        """While on, every stored-page read the server starts waits before it
        reads (a test seam of the port); off lets every held read go. While
        on, settle() does not wait for reads to finish."""
        raise ProviderUnsupported("cannot hold stored-page reads")

    def serve_reads_pending(self) -> int:
        """Stored-page reads started and not finished, summed over the
        server's processes (a positive signal: the server's own counters)."""
        raise ProviderUnsupported("cannot count pending stored-page reads")

    def request_aborted(self, method: str, path: str, host: Optional[str],
                        headers: HeaderLines, after_ms: int,
                        process: Optional[str] = None) -> bool:
        """Send the request, wait until the server has started on it (a
        positive signal of the provider's) and at least `after_ms`, then
        close the connection; return whether no byte of an answer had
        arrived by then. Returns once whatever the server started for it
        has finished."""
        raise ProviderUnsupported("cannot abort a request")

    def log_lines(self) -> List[str]:
        """The server's log lines since the row's setup, every process."""
        raise ProviderUnsupported("cannot read the server's log")

    def forbidden_line(self, on: bool) -> None:
        """The port's test seam: while on, a hit's header block reads as also
        carrying a line a hit never carries."""
        raise ProviderUnsupported("no forbidden-line seam")

    def record_hits(self, on: bool) -> None:
        """The port's test seam: while on, every hit also asks for a
        recording of the request it answered."""
        raise ProviderUnsupported("no record-hits seam")

    def stored_at(self, path: str, host: Optional[str]) -> Optional[int]:
        """When the URL's stored page was stored, in whole seconds of the
        wall clock, or None when none is. A read only."""
        raise ProviderUnsupported("cannot read when a page was stored")

    def rearm_breaker(self) -> None:
        """Re-arm the row's site's circuit breaker through the admin
        endpoint, naming the generation and trip time it reports; fails
        unless the re-arm succeeded."""
        raise ProviderUnsupported("cannot re-arm the circuit breaker")

    @abc.abstractmethod
    def purge_url(self, url: str, form: str) -> None:
        """Purge one URL: form PURGE (the method) or query (?purge=)."""

    @abc.abstractmethod
    def purge_global(self, via: str) -> None:
        """Purge everything: via admin or flush_file."""

    @abc.abstractmethod
    def set_origin_body(self, body: str) -> None:
        """Serve a different body from the origin from now on."""

    @abc.abstractmethod
    def hold_origin(self) -> None:
        """Make the origin hold its next response body until released."""

    @abc.abstractmethod
    def release_origin(self) -> None:
        """Let a held origin response go."""

    @abc.abstractmethod
    def set_mode(self, mode: str) -> None:
        """Switch the row's virtual host to another DaemonHtmlCache mode, the
        other knobs unchanged."""

    @abc.abstractmethod
    def held_requests(self) -> List[Tuple[str, str]]:
        """(method, path) of every origin response held now: its request
        reached the origin, its headers are out and its body waits for
        release_origin."""

    @abc.abstractmethod
    def process_ids(self) -> Dict[str, Set[str]]:
        """Which server process answered the row's requests since setup, as
        the server itself records it (for example the pid in its access
        log): {process name: ids} for every name a request was sent with,
        and "purge": ids of the processes that answered the row's purges.
        Called after the row's last step; a provider waits for the server's
        record of every answered request first."""


def load_cases(path: str = CASES_PATH) -> dict:
    with open(path, encoding="utf-8") as f:
        return json.load(f)


def send_raw(
    address: str,
    port: int,
    method: str,
    path: str,
    host: str,
    headers: HeaderLines,
    timeout_s: float = 60,
) -> Response:
    """One HTTP/1.1 request as a provider's transport: the path verbatim,
    every header line sent as given (Host included, nothing added but
    Content-Length for no body), every received line kept as its own pair."""
    conn = http.client.HTTPConnection(address, port, timeout=timeout_s)
    try:
        conn.putrequest(method, path, skip_host=True, skip_accept_encoding=True)
        conn.putheader("Host", host)
        for name, value in headers:
            conn.putheader(name, value)
        conn.endheaders()
        r = conn.getresponse()
        body = r.read()
        return Response(r.status, list(r.getheaders()), body)
    finally:
        conn.close()


def load_provider(port: str, server_config) -> Optional["Provider"]:
    """The lane's provider, or None when its port is not in PROVIDER_PORTS.
    A listed port whose module is missing raises."""
    if port not in PROVIDER_PORTS:
        return None
    module = importlib.import_module(
        f"pagespeed_test_framework.daemon_html_provider_{port}"
    )
    provider = module.make_provider(server_config)
    if provider.port != port:
        raise AssertionError(f"the {port} provider reports port {provider.port}")
    return provider


def required_keys(live: dict) -> Set[str]:
    """What a provider must report applied for this row (see setup)."""
    out = {k for k in ("mode", "agent_optimize", "worker") if k in live}
    out |= set(live.get("vhost", {}))
    out |= {f"origin.{k}" for k in live.get("origin", {})}
    return out


def ready_on(row: dict, port: Optional[str]) -> bool:
    """Whether the row runs on this port: a row that is not pending runs on
    every port (its `ports` still decide skips); a pending row runs only on
    the ports its `ready_ports` names, where the port's support is built,
    and stays pending on every other."""
    if "pending" not in row:
        return True
    return port is not None and port in row.get("ready_ports", [])


def live_rows(cases: dict, port: Optional[str] = None) -> List[dict]:
    """The live rows a lane runs: every row that is not pending, and on a
    port, the pending rows ready on it. A row pending on the lane's port is
    never run and never counted as a skip: see pending_rows."""
    return [r for r in cases["rows"]
            if "live" in r.get("runners", []) and ready_on(r, port)]


def lane_live_rows(cases: dict) -> List[dict]:
    """live_rows for the lane this process runs on
    (PAGESPEED_SERVER_TYPE, as conftest reads it)."""
    return live_rows(cases, lane_port(os.environ.get("PAGESPEED_SERVER_TYPE", "auto")))


# The live rows that run on every port and the ones held back, pinned so a
# row cannot leave the run unnoticed: marking a row pending, adding one, or
# naming a port in a row's ready_ports changes these in the same change.
# LIVE_ROWS_READY counts, per port, the pending rows that port runs.
LIVE_ROWS_THAT_RUN = 165
LIVE_ROWS_PENDING = 92
LIVE_ROWS_READY = {"apache": 0, "nginx": 67, "iis": 0}


# Rows the mode audit leaves out, each with the reason. In serve-cached-html
# an HTML request is evaluated twice, at the serve and at the recording, and
# the request-policy refusal counters count each evaluation (as they already
# do for a Markdown request in serve-variants), so a row that asserts those
# counters for HTML requests legitimately differs in that mode.
MODE_AUDIT_EXCLUDED = {
    "live-ajax-never-stores-never-hits":
        "asserts daemon_html_refused_request_header for HTML requests, which "
        "serve-cached-html also evaluates at the serve",
}


def mode_audit_rows(rows: List[dict]) -> List[dict]:
    """The mode audit: every row that runs serve-variants and asks for a
    Markdown copy, again in serve-cached-html. That mode serves the Markdown
    copies exactly as serve-variants does (its stored-HTML answer is a request
    without a Markdown preference), so each row must pass unchanged. Rows that
    switch or compare modes (set_mode, differential) are about the modes
    themselves and are left out. Each copy is marked `mode_audit`, carries its
    own id, and is checked by validate_row like any row."""
    out = []
    for row in rows:
        live = row.get("live", {})
        if live.get("mode") != "serve-variants" or row["id"] in MODE_AUDIT_EXCLUDED:
            continue
        text = json.dumps(live)
        if "text/markdown" not in text or "set_mode" in text or "differential" in text:
            continue
        audit = copy.deepcopy(row)
        audit["id"] = f"{row['id']}-in-{AUDIT_MODE}"
        audit["mode_audit"] = row["id"]
        audit["live"]["mode"] = AUDIT_MODE
        out.append(audit)
    return out


def pending_rows(cases: dict, port: Optional[str] = None) -> List[dict]:
    """The live rows held back as pending (on a port: those not ready on
    it), counted apart from the lane's run and skip counts. The change that
    adds a port's support names the port in the rows' ready_ports, and the
    change that adds the last port's removes the markers."""
    return [r for r in cases["rows"]
            if "live" in r.get("runners", []) and "pending" in r
            and not ready_on(r, port)]


def skip_reason(row: dict, port: str) -> Optional[str]:
    """The one allowed skip: the row's ports leave this port out."""
    ports = row.get("ports")
    if ports is not None and port not in ports:
        return f"row {row['id']} is for {', '.join(ports)}, not {port}"
    return None


def lane_port(server_type: str) -> Optional[str]:
    """The port a lane's PAGESPEED_SERVER_TYPE names, or None for a server
    with no HTML cache port (envoy). "auto" is the Apache lane."""
    if server_type in ("apache", "auto", ""):
        return "apache"
    if server_type in ("nginx", "iis"):
        return server_type
    return None


# The lanes that allow no skip in the table: the reference lane runs every
# row whose ports include it, and the rows for other ports are left out of
# its collection (pytest reports them deselected), so its skip count is 0.
ZERO_SKIP_PORTS = frozenset(["apache"])


def lane_rows(rows: List[dict], port: Optional[str]) -> Tuple[List[dict], List[dict]]:
    """(rows the lane collects, rows it leaves out). Only a zero-skip lane
    leaves rows out: those whose ports exclude it. Every other lane collects
    the whole table and skips by skip_reason."""
    if port not in ZERO_SKIP_PORTS:
        return list(rows), []
    kept = [r for r in rows if skip_reason(r, port) is None]
    left = [r for r in rows if skip_reason(r, port) is not None]
    return kept, left


def skip_violations(port: str, skipped: Dict[str, str], rows_by_id: Dict[str, dict]) -> List[str]:
    """The skips a lane may not report, given {row id: skip reason}. On a
    zero-skip lane every skip is one. On another lane a skip is allowed only
    for a row whose ports exclude the lane, whatever reason it was given."""
    out: List[str] = []
    for rid, reason in sorted(skipped.items()):
        row = rows_by_id.get(rid)
        if port in ZERO_SKIP_PORTS:
            out.append(f"{rid}: skipped on the {port} lane, which allows no skip ({reason})")
        elif row is None or skip_reason(row, port) is None:
            out.append(f"{rid}: skipped on the {port} lane, but its ports include {port} ({reason})")
    return out


def validate_row(row: dict, bodies: Dict[str, str]) -> List[str]:
    """Every key the row uses is one this runner acts on. A key it does not
    know would otherwise be silently ignored."""
    errors: List[str] = []
    rid = row.get("id", "?")

    def unknown(where: str, obj: dict, allowed) -> None:
        if not isinstance(obj, dict):
            errors.append(f"{rid}: {where} is not an object")
            return
        for key in obj:
            if key not in allowed:
                errors.append(f"{rid}: unknown {where} key {key}")

    live = row.get("live")
    if live is None:
        return [f"{rid}: no live body"]
    unknown("live", live, LIVE_KEYS)
    if live.get("mode") not in MODES and not (
            row.get("mode_audit") and live.get("mode") == AUDIT_MODE):
        errors.append(f"{rid}: mode {live.get('mode')}")
    for port in row.get("ports", []):
        if port not in PORTS:
            errors.append(f"{rid}: port {port}")
    unknown("vhost", live.get("vhost", {}), VHOST_KNOBS)
    origin = live.get("origin", {})
    if isinstance(origin, dict) and "app" in origin:
        unknown("origin", origin, ADVERSARIAL_ORIGIN_KEYS)
        if origin.get("app") != "adversarial" or origin.get("kind") not in ORIGIN_KINDS:
            errors.append(f"{rid}: origin names app adversarial and a kind of "
                          f"{', '.join(sorted(ORIGIN_KINDS))}")
    else:
        unknown("origin", origin, ORIGIN_KEYS)
        if origin.get("body_ref") not in bodies:
            errors.append(f"{rid}: origin body_ref")
    steps = live.get("steps", [])
    if not steps:
        errors.append(f"{rid}: no steps")
    for i, step in enumerate(steps):
        where = f"step {i}"
        unknown(where, step, STEP_KEYS)
        unknown(f"{where} request", step.get("request", {}), REQUEST_KEYS)
        for op in step.get("pre", []):
            if not isinstance(op, dict) or len(op) != 1:
                errors.append(f"{rid}: {where} op is not a one-key object")
                continue
            name = next(iter(op))
            if name not in OPS:
                errors.append(f"{rid}: {where} unknown op {name}")
            if name == "origin_set" and op[name].get("body_ref") not in bodies:
                errors.append(f"{rid}: {where} origin_set body_ref")
            if name == "set_mode" and op[name].get("mode") not in MODES:
                errors.append(f"{rid}: {where} set_mode mode")
            if name == "origin_fail" and (
                not isinstance(op[name], dict) or set(op[name]) != {"path", "status"}
            ):
                errors.append(f"{rid}: {where} origin_fail names path and status")
            if name == "release_slow" and (
                not isinstance(op[name], dict) or not set(op[name]) <= {"sticky"}
            ):
                errors.append(f"{rid}: {where} release_slow takes only sticky")
            if name == "set_vhost":
                if not isinstance(op[name], dict) or not op[name]:
                    errors.append(f"{rid}: {where} set_vhost names the knobs it sets")
                else:
                    unknown(f"{where} set_vhost", op[name], VHOST_KNOBS)
            if name == "protect" and (not isinstance(op[name], dict) or set(op[name]) != {
                    "variant"} or op[name]["variant"] not in PROTECT_VARIANTS):
                errors.append(f"{rid}: {where} protect names a variant of "
                              f"{', '.join(sorted(PROTECT_VARIANTS))}")
            if name in ("forbidden_line", "record_hits") and (
                    not isinstance(op[name], dict) or set(op[name]) != {"on"}
                    or not isinstance(op[name]["on"], bool)):
                errors.append(f"{rid}: {where} {name} names on (true or false)")
            if name == "sleep_until_age" and (not isinstance(op[name], dict) or set(
                    op[name]) != {"s"} or not isinstance(op[name]["s"], int) or op[name]["s"] < 0):
                errors.append(f"{rid}: {where} sleep_until_age names s (whole seconds)")
            if name in ("fill_read_queue", "rearm_breaker") and op[name] != {}:
                errors.append(f"{rid}: {where} {name} takes no arguments")
            if name == "purge_url" and (not isinstance(op[name], dict) or not set(op[name]) <= {
                    "url", "form", "during_read"} or "url" not in op[name]):
                errors.append(f"{rid}: {where} purge_url names url (form, during_read)")
            if name == "wait_origin_held" and (
                not isinstance(op[name], dict)
                or set(op[name]) != {"method", "path", "timeout_s"}
            ):
                errors.append(f"{rid}: {where} wait_origin_held names method, path and timeout_s")
        names = [next(iter(op)) for op in step.get("pre", []) if isinstance(op, dict) and len(op) == 1]
        if "release_origin" in names:
            # The purge must race a request the origin really holds: wait
            # for it before any purge and before the release.
            first_purge = min([i for i, n in enumerate(names) if n in PURGE_OPS] or [len(names)])
            release = names.index("release_origin")
            if "wait_origin_held" not in names or names.index("wait_origin_held") > min(
                first_purge, release
            ):
                errors.append(
                    f"{rid}: {where} releases the origin without waiting for the held "
                    "request first (wait_origin_held before any purge and the release)"
                )
        expect = step.get("expect", {})
        unknown(f"{where} expect", expect, EXPECT_KEYS)
        if step.get("background"):
            for key in expect:
                if key in EXPECT_KEYS and key not in BACKGROUND_EXPECT_KEYS:
                    errors.append(
                        f"{rid}: {where} is a background step and cannot assert {key}"
                    )
        if not expect:
            errors.append(f"{rid}: {where} expects nothing")
        if "window" in step:
            errors += _validate_window(rid, where, step)
        for name, spec in expect.get("headers_exact", {}).items():
            unknown(f"{where} headers_exact {name}", spec, HEADER_EXPECT_KEYS)
            if "count" not in spec:
                errors.append(f"{rid}: {where} headers_exact {name} has no count")
        if "body_ref" in expect and expect["body_ref"] not in bodies:
            errors.append(f"{rid}: {where} body_ref")
        contains = expect.get("body_contains", [])
        if not isinstance(contains, list) or not all(
            isinstance(t, str) and t for t in contains
        ):
            errors.append(f"{rid}: {where} body_contains is not a list of strings")
        for key, at in [("decoded_equals_step", expect.get("decoded_equals_step"))] + [
                ("header_equals_step", v) for v in expect.get("header_equals_step", {}).values()]:
            if at is None:
                continue
            if not isinstance(at, int) or isinstance(at, bool) or not 0 <= at < i:
                errors.append(f"{rid}: {where} {key} names no earlier step")
            elif steps[at].get("background") or "window" in steps[at]:
                errors.append(f"{rid}: {where} {key} names a step whose response is not kept")
        for op in step.get("pre", []):
            if not isinstance(op, dict) or len(op) != 1:
                continue
            name, arg = next(iter(op.items()))
            if name == "wait_coded" and (
                    not isinstance(arg, dict) or not set(arg) <= {"codings", "timeout_s"}
                    or not arg.get("codings") or not set(arg["codings"]) <= CODINGS):
                errors.append(f"{rid}: {where} wait_coded names codings (br, gzip) and timeout_s")
            if name == "restart_worker" and (
                    not isinstance(arg, dict) or set(arg) != {"gzip_level", "brotli_level"}):
                errors.append(f"{rid}: {where} restart_worker names gzip_level and brotli_level")
        if names.count("fill_read_queue") + sum(
                1 for op in step.get("pre", []) if isinstance(op, dict)
                and isinstance(op.get("purge_url"), dict)
                and op["purge_url"].get("during_read")) > 1:
            errors.append(f"{rid}: {where} holds stored-page reads twice in one step")
        if (("fill_read_queue" in names or any(
                isinstance(op, dict) and isinstance(op.get("purge_url"), dict)
                and op["purge_url"].get("during_read") for op in step.get("pre", [])))
                and (step.get("background") or "window" in step)):
            errors.append(f"{rid}: {where} a held read needs a plain step")
        errors += _validate_m2_expect(rid, where, step)
        errors += _validate_serve_expect(rid, where, i, steps)
        diff = expect.get("differential")
        if diff is not None:
            unknown(f"{where} differential", diff, {"against", "allow_vary_accept"})
            for mode in diff.get("against", []):
                if mode not in MODES:
                    errors.append(f"{rid}: {where} differential mode {mode}")
    return errors


def _validate_m2_expect(rid: str, where: str, step: dict) -> List[str]:
    errors: List[str] = []
    expect = step.get("expect", {})
    ops = OP_EXPECT_KEYS & set(expect)
    if ops and (len(expect) != 1 or step.get("pre") or step.get("background")
                or "window" in step or step.get("process")):
        errors.append(f"{rid}: {where} {', '.join(sorted(ops))} runs requests of its own: "
                      "the step names nothing else")
    if "origin_requests_delta" in expect:
        v = expect["origin_requests_delta"]
        if not isinstance(v, int) or isinstance(v, bool) or v < 0:
            errors.append(f"{rid}: {where} origin_requests_delta is a count")
    if "agent_class_once" in expect and expect["agent_class_once"] not in m2.AGENT_CLASS_COUNTERS:
        errors.append(f"{rid}: {where} agent_class_once is one of "
                      f"{', '.join(sorted(m2.AGENT_CLASS_COUNTERS))}")
    hvm = expect.get("hit_vs_miss")
    if hvm is not None:
        if not isinstance(hvm, dict) or set(hvm) != HIT_VS_MISS_KEYS:
            errors.append(f"{rid}: {where} hit_vs_miss names {', '.join(sorted(HIT_VS_MISS_KEYS))}")
        else:
            def count(v) -> bool:
                return isinstance(v, int) and not isinstance(v, bool) and v >= 1
            if not count(hvm["pairs"]) or hvm["pairs"] < 2:
                errors.append(f"{rid}: {where} hit_vs_miss needs at least 2 pairs to learn a mask")
            # The bound may be asked tighter, never wider.
            if not count(hvm["max_spans"]) or hvm["max_spans"] > m2.MAX_SPANS:
                errors.append(f"{rid}: {where} hit_vs_miss max_spans is 1 to {m2.MAX_SPANS}")
            if not count(hvm["max_span_bytes"]) or hvm["max_span_bytes"] > m2.MAX_SPAN_BYTES:
                errors.append(
                    f"{rid}: {where} hit_vs_miss max_span_bytes is 1 to {m2.MAX_SPAN_BYTES}")
    tb = expect.get("token_binding")
    if tb is not None:
        if not isinstance(tb, dict) or not set(tb) <= TOKEN_BINDING_KEYS or not (
                TOKEN_BINDING_KEYS - {"allowed"} <= set(tb)):
            errors.append(f"{rid}: {where} token_binding names paths, identities, "
                          "credentialed, anonymous_class (and allowed)")
        else:
            idents = tb["identities"]
            if not idents or not set(idents) <= set(m2.IDENTITIES):
                errors.append(f"{rid}: {where} token_binding identities are of "
                              f"{', '.join(m2.IDENTITIES)}")
            if not set(tb["anonymous_class"]) <= set(idents):
                errors.append(f"{rid}: {where} token_binding anonymous_class names "
                              "identities of the matrix")
            if not tb["credentialed"] or not set(tb["credentialed"]) <= set(m2.CREDENTIALED):
                errors.append(f"{rid}: {where} token_binding credentialed values are of "
                              f"{', '.join(m2.CREDENTIALED)}")
            paths = tb["paths"]
            if not paths or not all(isinstance(p, str) and p.startswith("/") for p in paths):
                errors.append(f"{rid}: {where} token_binding paths are request paths")
            for a in tb.get("allowed", []):
                if (not isinstance(a, dict) or set(a) != {"path", "credentialed", "label"}
                        or a["path"] not in paths or a["credentialed"] not in tb["credentialed"]
                        or not a["label"]):
                    errors.append(f"{rid}: {where} token_binding allowed names a path and a "
                                  "credentialed value of the matrix, with a label")
    return errors


MISS_EXPECT_KEYS = frozenset(
    ["body_equals_miss", "header_multiset_equals_miss", "expires_equals_storing_miss"])


def storing_miss(steps: List[dict], index: int) -> Optional[int]:
    """The step that stored the entry step `index` is compared with: the
    latest earlier step for the same path whose expect names stored: true,
    or None."""
    path = steps[index].get("request", {}).get("path")
    for j in range(index - 1, -1, -1):
        s = steps[j]
        if s.get("request", {}).get("path") == path and s.get("expect", {}).get(
                "stored") is True:
            return j
    return None


def _validate_serve_expect(rid: str, where: str, i: int, steps: List[dict]) -> List[str]:
    errors: List[str] = []
    step = steps[i]
    expect = step.get("expect", {})
    if not isinstance(expect, dict):
        return errors
    if "hit" in expect and not isinstance(expect["hit"], bool):
        errors.append(f"{rid}: {where} hit is true or false")
    if "status_in" in expect and (not isinstance(expect["status_in"], list) or not expect[
            "status_in"] or not all(isinstance(v, int) for v in expect["status_in"])):
        errors.append(f"{rid}: {where} status_in is a list of statuses")
    if "age_at_least" in expect and (not isinstance(expect["age_at_least"], int) or isinstance(
            expect["age_at_least"], bool) or expect["age_at_least"] < 0):
        errors.append(f"{rid}: {where} age_at_least is a count of seconds")
    for key in ("rewriter_visible", "client_aborted") + tuple(sorted(MISS_EXPECT_KEYS)):
        if key in expect and expect[key] is not True:
            errors.append(f"{rid}: {where} {key} is true when named")
    if MISS_EXPECT_KEYS & set(expect):
        at = storing_miss(steps, i)
        if at is None:
            errors.append(f"{rid}: {where} compares with the storing miss, but no earlier "
                          "step for its path expects stored: true")
        elif steps[at].get("background") or "window" in steps[at]:
            errors.append(f"{rid}: {where} the storing miss is a step whose response is "
                          "not kept")
    lc = expect.get("log_count")
    if lc is not None and (not isinstance(lc, dict) or set(lc) != {"contains", "count"}
                           or not isinstance(lc["contains"], str) or not lc["contains"]
                           or not isinstance(lc["count"], int) or lc["count"] < 0):
        errors.append(f"{rid}: {where} log_count names contains and count")
    if "body_cred_identity" in expect and expect["body_cred_identity"] not in m2.IDENTITIES:
        errors.append(f"{rid}: {where} body_cred_identity is one of "
                      f"{', '.join(m2.IDENTITIES)}")
    if "abort_after_ms" in step:
        v = step["abort_after_ms"]
        if not isinstance(v, int) or isinstance(v, bool) or v < 0:
            errors.append(f"{rid}: {where} abort_after_ms is a count of ms")
        if set(expect) != {"client_aborted"} or step.get("background") or "window" in step:
            errors.append(f"{rid}: {where} an aborted request expects client_aborted and "
                          "nothing else")
    elif "client_aborted" in expect:
        errors.append(f"{rid}: {where} client_aborted needs abort_after_ms")
    return errors


def _validate_window(rid: str, where: str, step: dict) -> List[str]:
    errors: List[str] = []
    window = step["window"]
    if not isinstance(window, dict):
        return [f"{rid}: {where} window is not an object"]
    for key in window:
        if key not in WINDOW_KEYS:
            errors.append(f"{rid}: unknown {where} window key {key}")
    for key in WINDOW_KEYS - {"stale"}:
        value = window.get(key)
        if not isinstance(value, (int, float)) or value <= 0:
            errors.append(f"{rid}: {where} window {key} must be a positive number")
    stale = window.get("stale")
    if not isinstance(stale, dict) or set(stale) != WINDOW_STALE_KEYS:
        errors.append(f"{rid}: {where} window stale must name content_type")
    if step.get("background"):
        errors.append(f"{rid}: {where} a window step cannot be a background step")
    if not step.get("process"):
        errors.append(f"{rid}: {where} a window step names the process it watches")
    if not any(next(iter(op), None) in PURGE_OPS for op in step.get("pre", [])
               if isinstance(op, dict)):
        errors.append(f"{rid}: {where} a window step starts at a purge in its pre ops")
    expect = step.get("expect", {})
    for key in expect:
        if key not in BACKGROUND_EXPECT_KEYS:
            errors.append(f"{rid}: {where} a window step cannot assert {key}")
    if "content_type" not in expect:
        errors.append(f"{rid}: {where} a window step expects a content_type")
    elif isinstance(stale, dict) and media_type(str(stale.get("content_type", ""))) == media_type(
        expect["content_type"]
    ):
        errors.append(f"{rid}: {where} window stale and expect name the same content type")
    try:
        if window["observe_s"] <= window["stale_max_s"] + window["margin_s"]:
            errors.append(
                f"{rid}: {where} window observe_s must outlast stale_max_s plus margin_s"
            )
    except (KeyError, TypeError):
        pass
    return errors


def media_type(value: str) -> str:
    return value.split(";", 1)[0].strip().lower()


def _vary_without_accept(headers: HeaderLines) -> Tuple[HeaderLines, bool]:
    """The header lines with one `Accept` token taken out of the Vary
    lines (a Vary line left empty is dropped), and whether one was."""
    out: HeaderLines = []
    removed = False
    for name, value in headers:
        if name.lower() == "vary" and not removed:
            tokens = [t.strip() for t in value.split(",") if t.strip()]
            kept = []
            for t in tokens:
                if not removed and t.lower() == "accept":
                    removed = True
                    continue
                kept.append(t)
            if not kept:
                continue
            value = ", ".join(kept)
        out.append((name, value))
    return out, removed


def _header_multiset(headers: HeaderLines) -> List[Tuple[str, str]]:
    return sorted(
        (n.lower(), v) for n, v in headers if n.lower() not in VOLATILE_LINES
    )


@dataclass
class _Background:
    index: int
    step: dict
    thread: threading.Thread
    result: dict = field(default_factory=dict)


def _brotli_module():
    """The Python brotli module when it is importable (a host that has no
    libbrotlidec, such as the IIS rig's guest, gets it with the test
    payload), or None."""
    try:
        return importlib.import_module("brotli")
    except ImportError:
        return None


def _brotli_decoder():
    """libbrotlidec through ctypes (the image has the library, not the Python
    module), or None."""
    name = ctypes.util.find_library("brotlidec") or "libbrotlidec.so.1"
    try:
        lib = ctypes.CDLL(name)
    except OSError:
        return None
    lib.BrotliDecoderDecompress.restype = ctypes.c_int
    lib.BrotliDecoderDecompress.argtypes = [
        ctypes.c_size_t, ctypes.c_char_p, ctypes.POINTER(ctypes.c_size_t),
        ctypes.c_char_p]
    return lib


def decode_body(r: Response) -> bytes:
    """The body decoded by its one Content-Encoding line: none (or identity),
    gzip or br. Raises ValueError for anything else, or a body that does not
    decode."""
    codings = r.lines("Content-Encoding")
    if not codings or [c.strip().lower() for c in codings] == ["identity"]:
        return r.body
    if len(codings) != 1:
        raise ValueError(f"{len(codings)} Content-Encoding lines {codings!r}")
    coding = codings[0].strip().lower()
    if coding == "gzip":
        return gzip.decompress(r.body)
    if coding == "br":
        module = _brotli_module()
        if module is not None:
            try:
                return module.decompress(r.body)
            except Exception as e:  # the module's own error type
                raise ValueError(f"the br body does not decode: {e}") from e
        lib = _brotli_decoder()
        if lib is None:
            raise ValueError("no brotli decoder (the brotli module or libbrotlidec) on this host")
        capacity = max(1024, len(r.body) * 64)
        while capacity <= 1 << 28:
            out = ctypes.create_string_buffer(capacity)
            size = ctypes.c_size_t(capacity)
            if lib.BrotliDecoderDecompress(len(r.body), r.body, ctypes.byref(size), out) == 1:
                return out.raw[: size.value]
            capacity *= 4
        raise ValueError("the br body does not decode")
    raise ValueError(f"Content-Encoding {coding!r}")


class RowRunner:
    """Drives one live row against a provider and collects every failure."""

    def __init__(
        self,
        provider: Provider,
        row: dict,
        bodies: Dict[str, str],
        sleep: Callable[[float], None] = time.sleep,
        clock: Callable[[], float] = time.monotonic,
        poll_s: float = 0.25,
        wall: Callable[[], float] = time.time,
    ) -> None:
        self.provider = provider
        self.wall = wall
        self.row = row
        self.live = row["live"]
        self.bodies = bodies
        self.sleep = sleep
        self.clock = clock
        self.poll_s = poll_s
        self.failures: List[str] = []
        self.markdown_etag: Optional[str] = None
        self.mode = self.live["mode"]
        # When the last purge op returned (the runner's clock).
        self.purged_at: Optional[float] = None
        # One record per window step run: what the watched process sent.
        self.windows: List[dict] = []
        # The response of each step run, by index (decoded_equals_step,
        # header_equals_step).
        self.responses: Dict[int, Response] = {}
        # What the hit_vs_miss and token_binding ops saw, per step index.
        self.hit_vs_miss: Dict[int, List[m2.HitVsMissRecord]] = {}
        self.token_binding: Dict[int, List[m2.BindingCell]] = {}

    # ---- entry

    def run(self) -> List[str]:
        errors = validate_row(self.row, self.bodies)
        if errors:
            return errors
        try:
            applied = self.provider.setup(self.row["id"], self.live, self.bodies)
        except ProviderUnsupported as e:
            return [f"{self.row['id']}: provider cannot set up the row: {e}"]
        pending: List[_Background] = []
        try:
            missing = sorted(required_keys(self.live) - set(applied or ()))
            if missing:
                self.failures.append(
                    f"{self.row['id']}: the provider did not apply {', '.join(missing)}"
                )
                return self.failures
            for index, step in enumerate(self.live["steps"]):
                try:
                    if step.get("background"):
                        pending.append(self._start_background(index, step))
                        continue
                    self._run_step(index, step)
                except ProviderUnsupported as e:
                    self._fail(index, f"provider cannot run the step: {e}")
                # A background step is checked once the step after it ran.
                for bg in pending:
                    self._join(bg)
                pending = []
            for bg in pending:
                self._join(bg)
            pending = []
            self._check_processes()
        finally:
            for bg in pending:
                self._join(bg)
            self.provider.teardown()
        return self.failures

    # ---- steps

    def _fail(self, index: int, what: str) -> None:
        self.failures.append(f"{self.row['id']} step {index}: {what}")

    def _request_headers(self, request: dict) -> HeaderLines:
        out: HeaderLines = []
        for name, value in request.get("headers", []):
            if MARKDOWN_ETAG in value:
                if self.markdown_etag is None:
                    raise ProviderUnsupported(
                        "$markdown_etag before any Markdown 200 in the row"
                    )
                value = value.replace(MARKDOWN_ETAG, self.markdown_etag)
            out.append((name, value))
        return out

    def _send(self, step: dict) -> Response:
        request = step["request"]
        return self.provider.request(
            request["method"],
            request["path"],
            request.get("host"),
            self._request_headers(request),
            step.get("process"),
        )

    def _run_pre(self, index: int, step: dict) -> List[Tuple[str, dict]]:
        """Runs the step's pre ops; returns the ones that hold stored-page
        reads around the step's own request (a purge during_read,
        fill_read_queue), which _run_step runs there."""
        request = step["request"]
        held: List[Tuple[str, dict]] = []
        for op in step.get("pre", []):
            name, arg = next(iter(op.items()))
            if name == "fill_read_queue" or (name == "purge_url" and arg.get("during_read")):
                held.append((name, arg))
            elif name == "protect":
                self.provider.protect(arg["variant"])
            elif name == "forbidden_line":
                self.provider.forbidden_line(bool(arg["on"]))
            elif name == "record_hits":
                self.provider.record_hits(bool(arg["on"]))
            elif name == "rearm_breaker":
                self.provider.rearm_breaker()
            elif name == "sleep_until_age":
                self.provider.settle()
                at = self.provider.stored_at(request["path"], request.get("host"))
                if at is None:
                    self._fail(index, "sleep_until_age: the page is not stored")
                else:
                    wait = at + float(arg["s"]) + 0.05 - self.wall()
                    if wait > 0:
                        self.sleep(wait)
            elif name == "sleep_s":
                self.sleep(float(arg["s"]))
            elif name == "wait_markdown":
                self._wait_markdown(index, request, arg)
            elif name == "purge_url":
                self.provider.purge_url(arg["url"], arg.get("form", "PURGE"))
                self.purged_at = self.clock()
            elif name == "purge_global":
                self.provider.purge_global(arg["via"])
                self.purged_at = self.clock()
            elif name == "origin_set":
                self.provider.set_origin_body(self.bodies[arg["body_ref"]])
            elif name == "hold_origin":
                self.provider.hold_origin()
            elif name == "release_origin":
                self.provider.release_origin()
            elif name == "set_mode":
                self.mode = arg["mode"]
                self.provider.set_mode(arg["mode"])
            elif name == "wait_origin_held":
                self._wait_origin_held(index, arg)
            elif name == "wait_coded":
                self._wait_coded(index, request, arg)
            elif name == "restart_worker":
                self.provider.restart_worker(int(arg["gzip_level"]), int(arg["brotli_level"]))
            elif name == "origin_fail":
                self.provider.origin_fail(arg["path"], int(arg["status"]))
            elif name == "release_slow":
                self.provider.release_slow(bool(arg.get("sticky", False)))
            elif name == "set_vhost":
                self.provider.set_vhost(dict(arg))
        return held

    def _wait_coded(self, index: int, request: dict, arg: dict) -> None:
        timeout = float(arg.get("timeout_s", 30))
        codings = list(arg["codings"])
        deadline = self.clock() + timeout
        while True:
            self.provider.settle()
            if self.provider.coded_ready(request["path"], request.get("host"), codings):
                return
            if self.clock() >= deadline:
                self._fail(index, f"the {'/'.join(codings)} copies not stored within {timeout:g} s")
                return
            self.sleep(self.poll_s)

    def _wait_origin_held(self, index: int, arg: dict) -> None:
        want = (arg["method"], arg["path"])
        timeout = float(arg["timeout_s"])
        deadline = self.clock() + timeout
        while True:
            if want in self.provider.held_requests():
                return
            if self.clock() >= deadline:
                self._fail(index, f"the origin never held {want[0]} {want[1]} "
                                  f"within {timeout:g} s")
                return
            self.sleep(min(self.poll_s, 0.05))

    def _check_processes(self) -> None:
        """A row that names processes ran on distinct server processes, and
        a window's purges were answered by a process it does not watch."""
        steps = self.live["steps"]
        named = sorted({s["process"] for s in steps if s.get("process")})
        if not named:
            return
        rid = self.row["id"]
        try:
            ids = self.provider.process_ids()
        except ProviderUnsupported as e:
            self.failures.append(f"{rid}: provider cannot tell its server processes apart: {e}")
            return
        seen: Dict[str, str] = {}
        for name in named:
            got = ids.get(name, set())
            if len(got) != 1:
                self.failures.append(
                    f"{rid}: process {name} was answered by {len(got)} server "
                    f"processes {sorted(got)}, expected exactly one")
                continue
            pid = next(iter(got))
            if pid in seen:
                self.failures.append(
                    f"{rid}: processes {seen[pid]} and {name} are the same server process ({pid})")
            seen[pid] = name
        for name in sorted({s["process"] for s in steps if "window" in s}):
            purges = ids.get("purge", set())
            if not purges:
                self.failures.append(f"{rid}: no server process recorded for the purge")
            elif purges & ids.get(name, set()):
                self.failures.append(
                    f"{rid}: the purge was answered by the watched process {name} "
                    f"({sorted(purges & ids.get(name, set()))})")

    def _wait_markdown(self, index: int, request: dict, arg: dict) -> None:
        timeout = float(arg.get("timeout_s", 30))
        expect_ready = arg.get("expect_ready", True)
        deadline = self.clock() + timeout
        while True:
            self.provider.settle()
            if self.provider.markdown_ready(request["path"], request.get("host")):
                if not expect_ready:
                    self._fail(index, "the Markdown copy became servable")
                return
            # Waiting on can only time out: name the cause instead.
            if expect_ready and self.provider.parent_stale(request["path"], request.get("host")):
                self._fail(index, "the parent went stale before its Markdown copy was servable "
                                  f"(after {timeout - (deadline - self.clock()):.1f} s)")
                return
            if self.clock() >= deadline:
                if expect_ready:
                    self._fail(
                        index, f"the Markdown copy not servable within {timeout:g} s"
                    )
                return
            self.sleep(self.poll_s)

    def _run_step(self, index: int, step: dict) -> None:
        # The step's counter delta covers its pre ops too: a commit a pre op
        # lets go (release_origin) is counted in the step that released it.
        expect = step["expect"]
        if "window" in step:
            self._run_window(index, step)
            return
        if OP_EXPECT_KEYS & set(expect):
            self._run_op(index, step)
            return
        self.provider.settle()
        counters_before = self.provider.counters() if "counter_delta" in expect else None
        held = self._run_pre(index, step)
        self.provider.settle()
        if "abort_after_ms" in step:
            request = step["request"]
            if not self.provider.request_aborted(
                    request["method"], request["path"], request.get("host"),
                    self._request_headers(request), int(step["abort_after_ms"]),
                    step.get("process")):
                self._fail(index, "an answer arrived before the client closed the connection")
            return
        origin_before = len(self.provider.origin_requests())
        # The class counters around the one request, after the pre ops.
        class_before = (m2.agent_class_counters(self.provider)
                        if "agent_class_once" in expect else None)
        served_before = (self.provider.counters().get(SERVED_HTML, 0)
                         if "hit" in expect else None)
        debug_before = self.provider.counters() if os.environ.get("PAGESPEED_DHC_DEBUG") else None
        queue: List[threading.Thread] = []
        queue_answers: List[object] = []
        try:
            if held:
                name, arg = held[0]
                if name == "fill_read_queue":
                    queue = self._fill_read_queue(index, step, queue_answers)
                    response = self._send(step)
                else:
                    response = self._send_with_purge_during_read(index, step, arg)
            else:
                response = self._send(step)
            self.responses[index] = response
            if debug_before is not None:
                # The counters the step's request moved, for a reader of a
                # failure (PAGESPEED_DHC_DEBUG).
                self.provider.settle()
                after = self.provider.counters()
                moved = {k: after.get(k, 0) - debug_before.get(k, 0) for k in after
                         if after.get(k, 0) != debug_before.get(k, 0)}
                print(f"dhc counters {self.row['id']} step {index}: {moved}", flush=True)
            self._check(index, step, response, counters_before, origin_before)
            # Before a filled queue is let go: its requests are hits of their own.
            if served_before is not None:
                self._check_hit(index, expect, response, served_before, origin_before)
        finally:
            if queue:
                self.provider.hold_serve_reads(False)
                for t in queue:
                    t.join(120)
                if any(t.is_alive() for t in queue):
                    self._fail(index, "a request of the filled read queue never completed")
                bad = [a for a in queue_answers if not (isinstance(a, Response)
                                                        and a.status == 200)]
                if bad:
                    self._fail(index, f"{len(bad)} requests of the filled read queue were not "
                                      f"answered 200: {bad[0]!r}"[:400])
        if class_before is not None:
            self.provider.settle()
            after = m2.agent_class_counters(self.provider)
            for f in m2.agent_class_once_failures(class_before, after,
                                                  expect["agent_class_once"]):
                self._fail(index, f)

    def _check_hit(self, index: int, expect: dict, response: Response, served_before: int,
                   origin_before: int) -> None:
        self.provider.settle()
        served = self.provider.counters().get(SERVED_HTML, 0) - served_before
        want = 1 if expect["hit"] else 0
        if served != want:
            self._fail(index, f"{SERVED_HTML} moved by {served} around the request, "
                              f"expected {want} (hit: {str(expect['hit']).lower()})")
        if expect["hit"]:
            got = len(self.provider.origin_requests()) - origin_before
            if got != 0 or response.status != 200:
                self._fail(index, f"a hit, but the origin received {got} requests and the "
                                  f"status is {response.status}")

    def _wait_reads_pending(self, index: int, want: int) -> bool:
        deadline = self.clock() + READ_PENDING_TIMEOUT_S
        while True:
            got = self.provider.serve_reads_pending()
            if got >= want:
                return True
            if self.clock() >= deadline:
                self._fail(index, f"{got} stored-page reads pending after "
                                  f"{READ_PENDING_TIMEOUT_S:g} s, expected {want}")
                return False
            self.sleep(min(self.poll_s, 0.05))

    def _send_with_purge_during_read(self, index: int, step: dict, arg: dict) -> Response:
        """The step's request with its stored-page read held, the purge made
        while the read is pending, then the read let go."""
        holder: dict = {}

        def go() -> None:
            try:
                holder["response"] = self._send(step)
            except Exception as e:  # reported below
                holder["error"] = e

        self.provider.hold_serve_reads(True)
        thread = threading.Thread(target=go, daemon=True)
        try:
            thread.start()
            if self._wait_reads_pending(index, 1):
                self.provider.purge_url(arg["url"], arg.get("form", "PURGE"))
                self.purged_at = self.clock()
        finally:
            self.provider.hold_serve_reads(False)
        thread.join(120)
        if thread.is_alive():
            raise ProviderUnsupported("the request with a held read never completed")
        if "error" in holder:
            raise holder["error"]
        return holder["response"]

    def _fill_read_queue(self, index: int, step: dict,
                         answers: List[object]) -> List[threading.Thread]:
        """Holds stored-page reads and sends the step's request
        read_queue_capacity times in the background, until that many reads
        are pending; the caller lets them go after the step's own request."""
        n = int(self.provider.read_queue_capacity)
        if n <= 0:
            raise ProviderUnsupported("the port has no stored-page read queue")
        lock = threading.Lock()

        def go() -> None:
            try:
                r: object = self._send(step)
            except Exception as e:  # reported by the caller
                r = e
            with lock:
                answers.append(r)

        self.provider.hold_serve_reads(True)
        threads = [threading.Thread(target=go, daemon=True) for _ in range(n)]
        for t in threads:
            t.start()
        self._wait_reads_pending(index, n)
        return threads

    def _run_op(self, index: int, step: dict) -> None:
        """A step whose expect is one op that sends requests of its own,
        from the step's request."""
        expect = step["expect"]
        request = step["request"]
        headers = self._request_headers(request)
        if "hit_vs_miss" in expect:
            spec = expect["hit_vs_miss"]
            record = m2.HitVsMissRecord(request["path"])
            self.hit_vs_miss.setdefault(index, []).append(record)
            failures = m2.hit_vs_miss(
                self.provider, request["method"], request["path"], request.get("host"),
                headers, int(spec["pairs"]), int(spec["max_spans"]),
                int(spec["max_span_bytes"]), sleep=self.sleep, wall=self.wall,
                record=record)
        else:
            cells: List[m2.BindingCell] = []
            self.token_binding[index] = cells
            failures = m2.token_binding(self.provider, request["method"], request.get("host"),
                                        headers, expect["token_binding"], record=cells,
                                        sleep=self.sleep, wall=self.wall)
        for f in failures:
            self._fail(index, f)

    def _run_window(self, index: int, step: dict) -> None:
        """Watches one process across a purge: the pre-purge entry (a
        response matching `stale`) may be served only for a request sent
        within stale_max_s + margin_s of the purge, never again once a
        response did not match it, and every other response meets
        `expect`. It stops at the first failure: one wrong answer is the
        finding, the ones after it add nothing."""
        window = step["window"]
        stale_type = media_type(window["stale"]["content_type"])
        self.provider.settle()
        self.purged_at = None
        self._run_pre(index, step)
        start = self.purged_at
        bound = float(window["stale_max_s"]) + float(window["margin_s"])
        record = {"step": index, "stale": 0, "miss": 0, "last_stale_s": None,
                  "first_miss_s": None}
        self.windows.append(record)
        while True:
            sent = self.clock() - start
            try:
                r = self._send(step)
            except (OSError, http.client.HTTPException) as e:
                self._fail(index, (f"the request sent {sent:.2f} s after the purge "
                                   f"failed in transport: {e!r}"))
                return
            stale = r.status == 200 and any(
                media_type(v) == stale_type for v in r.lines("Content-Type"))
            if stale:
                record["stale"] += 1
                record["last_stale_s"] = sent
                if record["first_miss_s"] is not None:
                    self._fail(index, (
                        f"the pre-purge entry was served for a request sent "
                        f"{sent:.2f} s after the purge, after a miss at "
                        f"{record['first_miss_s']:.2f} s"))
                    return
                if sent > bound:
                    self._fail(index, (
                        f"the pre-purge entry was still served for a request sent "
                        f"{sent:.2f} s after the purge (allowed: {window['stale_max_s']:g} s "
                        f"poll interval + {window['margin_s']:g} s margin)"))
                    return
            else:
                record["miss"] += 1
                if record["first_miss_s"] is None:
                    record["first_miss_s"] = sent
                before = len(self.failures)
                self._check(index, step, r, None, 0)
                if len(self.failures) > before:
                    return
            if self.clock() - start >= float(window["observe_s"]):
                return
            self.sleep(float(window["every_s"]))

    def _start_background(self, index: int, step: dict) -> _Background:
        self._run_pre(index, step)
        holder: dict = {}
        origin_before = 0  # A background step asserts no origin state.

        def go() -> None:
            try:
                holder["response"] = self._send(step)
            except Exception as e:  # reported when joined
                holder["error"] = e

        thread = threading.Thread(target=go, daemon=True)
        bg = _Background(index, step, thread, holder)
        holder["origin_before"] = origin_before
        thread.start()
        return bg

    def _join(self, bg: _Background) -> None:
        bg.thread.join(timeout=120)
        if bg.thread.is_alive():
            self._fail(bg.index, "the background request never completed")
            return
        if "error" in bg.result:
            error = bg.result["error"]
            if isinstance(error, ProviderUnsupported):
                self._fail(bg.index, f"provider cannot run the step: {error}")
            else:
                self._fail(bg.index, f"the background request failed: {error!r}")
            return
        self._check(bg.index, bg.step, bg.result["response"], None,
                    bg.result["origin_before"])

    # ---- expectations

    def _check(
        self,
        index: int,
        step: dict,
        r: Response,
        counters_before: Optional[Dict[str, int]],
        origin_before: int,
    ) -> None:
        expect = step["expect"]
        request = step["request"]
        fail = lambda what: self._fail(index, what)  # noqa: E731
        if not isinstance(r.headers, list) or not all(
            isinstance(h, tuple)
            and len(h) == 2
            and isinstance(h[0], str)
            and isinstance(h[1], str)
            for h in r.headers
        ):
            fail("the provider returned header lines that are not a list of (name, value) pairs")
            return
        if not step.get("background") and (
            set(expect) - BACKGROUND_EXPECT_KEYS - {"differential"}
        ):
            self.provider.settle()

        if r.status == 200 and any(
            media_type(v) == "text/markdown" for v in r.lines("Content-Type")
        ):
            etags = r.lines("ETag")
            if len(etags) == 1:
                self.markdown_etag = etags[0]

        if "status" in expect and r.status != expect["status"]:
            fail(f"status {r.status}, expected {expect['status']}")
        if "content_type" in expect:
            want = expect["content_type"]
            got = r.lines("Content-Type")
            if len(got) != 1:
                fail(f"{len(got)} Content-Type lines, expected one ({want})")
            elif ";" in want and got[0] != want:
                fail(f"Content-Type {got[0]!r}, expected {want!r}")
            elif ";" not in want and media_type(got[0]) != media_type(want):
                fail(f"Content-Type {got[0]!r}, expected media type {want!r}")
        exact = expect.get("headers_exact", {})
        for name, spec in exact.items():
            lines = r.lines(name)
            if len(lines) != spec["count"]:
                fail(f"{len(lines)} {name} lines {lines!r}, expected {spec['count']}")
                continue
            for value in lines:
                if "value" in spec and value != spec["value"]:
                    fail(f"{name}: {value!r}, expected {spec['value']!r}")
                if "contains" in spec and spec["contains"] not in value:
                    fail(f"{name}: {value!r} does not contain {spec['contains']!r}")
                if "tokens" in spec and [t.strip().lower() for t in value.split(",")] != [
                        t.lower() for t in spec["tokens"]]:
                    fail(f"{name}: {value!r}, expected the list {', '.join(spec['tokens'])}")
        if expect.get("headers_only"):
            allowed = {n.lower() for n in exact} | TRANSPORT_LINES
            for name, value in r.headers:
                if name.lower() not in allowed:
                    fail(f"header {name}: {value} is outside the allowed set")
            for name in sorted(TRANSPORT_LINES):
                count = len(r.lines(name))
                if count > 1:
                    fail(f"{count} {name.title()} lines; a transport line may appear once")
            if r.lines("Transfer-Encoding") and r.lines("Content-Length"):
                fail("Transfer-Encoding beside Content-Length (RFC 9112 section 6.3)")
        for name in expect.get("headers_absent", []):
            if r.lines(name):
                fail(f"header {name} present: {r.lines(name)!r}")
        if "body_ref" in expect:
            want = self.bodies[expect["body_ref"]].encode("utf-8")
            if r.body != want:
                fail(f"body is not {expect['body_ref']} ({len(r.body)} bytes)")
        for text in expect.get("body_contains", []):
            if text.encode("utf-8") not in r.body:
                fail(f"body does not contain {text!r}")
        if "body_bytes" in expect and len(r.body) != expect["body_bytes"]:
            fail(f"{len(r.body)} body bytes, expected {expect['body_bytes']}")
        if expect.get("length_matches_body"):
            lengths = r.lines("Content-Length")
            if len(lengths) != 1 or lengths[0].strip() != str(len(r.body)):
                fail(f"Content-Length {lengths!r} for {len(r.body)} body bytes")
        if "stored" in expect or "stored_lifetime_s" in expect or "sidecar_absent" in expect:
            entry = self.provider.stored_entry(request["path"], request.get("host"))
            if "stored" in expect and (entry is not None) != expect["stored"]:
                fail("stored" if entry is not None else "not stored")
            if entry is not None and "stored_lifetime_s" in expect:
                if entry.lifetime_s != expect["stored_lifetime_s"]:
                    fail(
                        f"stored lifetime {entry.lifetime_s} s, expected "
                        f"{expect['stored_lifetime_s']} s"
                    )
            elif entry is None and "stored_lifetime_s" in expect:
                fail("no stored entry to read the lifetime of")
            if "sidecar_absent" in expect:
                if entry is None:
                    fail("no stored entry to read the header block of")
                else:
                    names = {n.lower() for n, _ in (entry.sidecar or [])}
                    for name in expect["sidecar_absent"]:
                        if name.lower() in names:
                            fail(f"the stored header block carries {name}")
        if "origin_requests_delta" in expect:
            got = len(self.provider.origin_requests()) - origin_before
            if got != expect["origin_requests_delta"]:
                fail(f"the origin received {got} requests, expected "
                     f"{expect['origin_requests_delta']}")
        if "origin_saw" in expect or "origin_saw_absent" in expect:
            seen = self.provider.origin_requests()[origin_before:]
            for name, value in expect.get("origin_saw", {}).items():
                if not seen:
                    fail("the origin saw no request")
                    break
                got = [v for n, v in seen[-1] if n.lower() == name.lower()]
                if got != [value]:
                    fail(f"the origin saw {name} {got!r}, expected [{value!r}]")
            for name in expect.get("origin_saw_absent", []):
                for lines in seen:
                    got = [v for n, v in lines if n.lower() == name.lower()]
                    if got:
                        fail(f"the origin saw {name} {got!r}")
        if counters_before is not None:
            after = self.provider.counters()
            for name, delta in expect["counter_delta"].items():
                got = after.get(name, 0) - counters_before.get(name, 0)
                if got != delta:
                    fail(f"{name} moved by {got}, expected {delta}")
        if "decoded_equals_step" in expect:
            earlier = self.responses.get(expect["decoded_equals_step"])
            if earlier is None:
                fail(f"no response of step {expect['decoded_equals_step']} to compare with")
            else:
                try:
                    decoded = decode_body(r)
                except (ValueError, OSError, EOFError) as e:
                    fail(f"the body does not decode: {e}")
                else:
                    if decoded != earlier.body:
                        fail(f"the decoded body ({len(decoded)} bytes) is not step "
                             f"{expect['decoded_equals_step']}'s ({len(earlier.body)} bytes)")
        for name, at in expect.get("header_equals_step", {}).items():
            earlier = self.responses.get(at)
            if earlier is None:
                fail(f"no response of step {at} to compare {name} with")
            elif r.lines(name) != earlier.lines(name):
                fail(f"{name} {r.lines(name)!r}, step {at} had {earlier.lines(name)!r}")
        if "differential" in expect:
            self._differential(index, step, r, expect["differential"])
        self._check_serve(index, step, r, fail)

    def _check_serve(self, index: int, step: dict, r: Response, fail) -> None:
        """The expect keys for serving stored pages (see EXPECT_KEYS)."""
        expect = step["expect"]
        if "status_in" in expect and r.status not in expect["status_in"]:
            fail(f"status {r.status}, expected one of {expect['status_in']}")
        if "age_at_least" in expect:
            ages = r.lines("Age")
            if len(ages) != 1 or not ages[0].strip().isdigit():
                fail(f"Age lines {ages!r}, expected one whole number")
            elif int(ages[0]) < expect["age_at_least"]:
                fail(f"Age {ages[0]}, expected at least {expect['age_at_least']}")

        def decoded(resp: Response, what: str) -> Optional[bytes]:
            try:
                return decode_body(resp)
            except (ValueError, OSError, EOFError) as e:
                fail(f"the {what} body does not decode: {e}")
                return None

        if expect.get("rewriter_visible"):
            mark = self.provider.rewriter_mark
            if mark is None:
                raise ProviderUnsupported("the provider names no rewriter mark")
            body = decoded(r, "response")
            if body is not None and (mark[0] not in body or mark[1] in body):
                fail(f"the rewriter's change ({mark[0]!r} for {mark[1]!r}) is not in the body")
        if MISS_EXPECT_KEYS & set(expect):
            at = storing_miss(self.live["steps"], index)
            miss = self.responses.get(at) if at is not None else None
            if miss is None:
                fail(f"no response of the storing miss (step {at}) to compare with")
            else:
                if expect.get("body_equals_miss"):
                    mine, theirs = decoded(r, "response"), decoded(miss, "storing miss's")
                    if mine is not None and theirs is not None and mine != theirs:
                        at_byte = next((k for k, (a, b) in enumerate(zip(mine, theirs))
                                        if a != b), min(len(mine), len(theirs)))
                        fail(f"the body ({len(mine)} bytes) is not the storing miss's (step "
                             f"{at}, {len(theirs)} bytes); first difference at byte {at_byte}: "
                             f"{mine[at_byte:at_byte + 60]!r} vs {theirs[at_byte:at_byte + 60]!r}")
                if expect.get("header_multiset_equals_miss"):
                    for f in m2.header_failures(miss.headers, r.headers):
                        fail(f"against the storing miss (step {at}): {f}")
                if expect.get("expires_equals_storing_miss"):
                    if r.lines("Expires") != miss.lines("Expires"):
                        fail(f"Expires {r.lines('Expires')!r}, the storing miss (step {at}) "
                             f"had {miss.lines('Expires')!r}")
        if "log_count" in expect:
            want = expect["log_count"]
            got = [line for line in self.provider.log_lines() if want["contains"] in line]
            if len(got) != want["count"]:
                fail(f"{len(got)} log lines contain {want['contains']!r}, expected "
                     f"{want['count']}: {got[:3]!r}")
        if "body_cred_identity" in expect:
            name = expect["body_cred_identity"]
            _, cred = m2.adversarial.app().parse_markers(r.body)
            want = m2.expected_credential_hash(m2.IDENTITIES[name])
            if cred != want:
                fail(f"the body's credential hash is {cred}, the one minted for {name} is {want}")

    def _differential(self, index: int, step: dict, r: Response, diff: dict) -> None:
        primary = r.headers
        if diff.get("allow_vary_accept"):
            primary, removed = _vary_without_accept(primary)
            if not removed:
                self._fail(index, "serve-variants HTML carries no Vary: Accept")
        own_mode = self.mode
        try:
            for mode in diff["against"]:
                self.provider.set_mode(mode)
                other = self._send(step)
                other_headers = other.headers
                if diff.get("allow_vary_accept"):
                    # The other mode may vary on Accept for reasons of its
                    # own (another feature); only the token serve-variants
                    # adds is allowed to differ.
                    other_headers, _ = _vary_without_accept(other_headers)
                if other.status != r.status:
                    self._fail(index, f"{mode}: status {other.status} != {r.status}")
                if other.body != r.body:
                    self._fail(index, f"{mode}: the body differs")
                if _header_multiset(other_headers) != _header_multiset(primary):
                    self._fail(
                        index,
                        f"{mode}: headers differ: {other.headers!r} vs {r.headers!r}",
                    )
        finally:
            self.provider.set_mode(own_mode)


def run_row(
    provider: Provider,
    row: dict,
    bodies: Dict[str, str],
    sleep: Callable[[float], None] = time.sleep,
    clock: Callable[[], float] = time.monotonic,
    wall: Optional[Callable[[], float]] = None,
) -> List[str]:
    """Runs one live row; returns its failures (empty when it passed).
    The caller skips first when skip_reason gives a reason."""
    return RowRunner(provider, row, bodies, sleep=sleep, clock=clock,
                     wall=wall or time.time).run()
