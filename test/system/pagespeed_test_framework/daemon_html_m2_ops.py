# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""The live ops for serving cached HTML: hit versus miss, token binding and
the agent class of one request.

The live runner core (daemon_html_conformance) runs them for a row's step;
a probe against a deployed server runs them directly. Each op uses only a
few provider methods, named in its docstring, so a probe implements just
those.

The hit-versus-miss rule
------------------------
For the same anonymous request, with the miss forced by a URL purge followed
by the first request:

  * the hit's header lines, as a multiset, equal the storing miss's, except
    that Date and Server are compared by presence only, Age is on the hit
    (exactly one line) and left out of the comparison, Expires on the hit is
    the storing miss's Expires line for line, and ETag and Last-Modified are
    removed from the miss (the hit never carries them, nor Set-Cookie);
    Accept-Ranges, which whatever serves a response stamps on it (httpd's
    default handler on a static miss), is not compared;
  * the hit's body equals the reference miss's body outside a learned mask.

The mask is learned from the misses: the spans where two misses differ from
each other (a rewriter nonce, the origin's per-response token), in the
reference (first) miss's bytes. It is bounded: at most MAX_SPANS spans of at
most MAX_SPAN_BYTES bytes each. A mask that would need more fails the check
instead of widening, and a span that would cover the body's credential-hash
field fails it too: that field is never masked, so a body minted for other
credentials always shows.

Bodies are compared as runs of word bytes ([A-Za-z0-9_-]) and single other
bytes, so a random token differs as one span, never as a scatter of single
characters that happen to agree.
"""

import difflib
import math
import re
import time
from dataclasses import dataclass, field
from typing import Callable, Dict, Iterable, List, Optional, Sequence, Tuple

from pagespeed_test_framework import daemon_html_adversarial as adversarial

HeaderLines = List[Tuple[str, str]]

# The bound of the mask: a row may ask for less, never for more.
MAX_SPANS = 8
MAX_SPAN_BYTES = 64

_RUN_RE = re.compile(rb"[A-Za-z0-9_-]+|.", re.S)
_CRED_FIELD_RE = re.compile(rb"cred:[0-9A-F]{16}:cred")

# Lines a hit and its miss each have their own of: per connection.
_CONNECTION_LINES = frozenset(["connection", "keep-alive"])


class MaskBoundExceeded(Exception):
    """The misses differ by more than the bounded mask may cover."""


@dataclass(frozen=True)
class Span:
    """[start, end) of the reference body; `width` is the larger of the two
    sides' byte counts (a span where bytes were inserted is empty in the
    reference but not narrow)."""

    start: int
    end: int
    width: int

    def covers(self, start: int, end: int) -> bool:
        return self.start <= start and end <= self.end


@dataclass(frozen=True)
class Difference:
    """One differing region: [start, end) of the reference, [ostart, oend) of
    the other body."""

    start: int
    end: int
    ostart: int
    oend: int

    @property
    def width(self) -> int:
        return max(self.end - self.start, self.oend - self.ostart)


def _runs(body: bytes) -> List[Tuple[int, int]]:
    return [m.span() for m in _RUN_RE.finditer(body)]


def differences(ref: bytes, other: bytes) -> List[Difference]:
    """The regions where `other` differs from `ref`, by runs."""
    a, b = _runs(ref), _runs(other)
    sm = difflib.SequenceMatcher(None, [ref[s:e] for s, e in a],
                                 [other[s:e] for s, e in b], autojunk=False)
    out: List[Difference] = []
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        start = a[i1][0] if i1 < len(a) else len(ref)
        end = a[i2 - 1][1] if i2 > i1 else start
        ostart = b[j1][0] if j1 < len(b) else len(other)
        oend = b[j2 - 1][1] if j2 > j1 else ostart
        out.append(Difference(start, end, ostart, oend))
    return out


def credential_fields(body: bytes) -> List[Tuple[int, int]]:
    """[start, end) of each credential-hash field of the body."""
    return [m.span() for m in _CRED_FIELD_RE.finditer(body)]


def _touches(start: int, end: int, fields: Iterable[Tuple[int, int]]) -> bool:
    for fs, fe in fields:
        if start == end:
            if fs < start < fe:
                return True
        elif start < fe and fs < end:
            return True
    return False


def _check_bound(max_spans: int, max_span_bytes: int) -> None:
    """A caller may tighten the bound, never widen it."""
    if not 1 <= max_spans <= MAX_SPANS or not 1 <= max_span_bytes <= MAX_SPAN_BYTES:
        raise ValueError(f"the mask bound is at most {MAX_SPANS} spans of {MAX_SPAN_BYTES} "
                         f"bytes (asked: {max_spans} spans of {max_span_bytes} bytes)")


def _credential_difference(ref: bytes, other: bytes, d: Difference) -> bool:
    """The difference touches a credential-hash field of either body."""
    return (_touches(d.start, d.end, credential_fields(ref))
            or _touches(d.ostart, d.oend, credential_fields(other)))


def credential_field_failures(bodies: Sequence[bytes]) -> List[str]:
    """Fails closed on a field the comparison could not protect: every body
    carries the same number of credential-hash fields as the first, and at
    most one."""
    if not bodies:
        return []
    want = len(credential_fields(bodies[0]))
    out = []
    if want > 1:
        out.append(f"the first body carries {want} credential-hash fields, expected one")
    for i, body in enumerate(bodies[1:], 1):
        got = len(credential_fields(body))
        if got != want:
            out.append(f"body {i} carries {got} credential-hash fields, the first {want}")
    return out


def learn_mask(misses: Sequence[bytes], max_spans: int = MAX_SPANS,
               max_span_bytes: int = MAX_SPAN_BYTES) -> List[Span]:
    """The spans of misses[0] where any later miss differs from it, merged
    where they touch. Raises MaskBoundExceeded when that takes more than
    `max_spans` spans, a span wider than `max_span_bytes`, or a span over a
    credential-hash field of any miss (or when the misses do not carry the
    same credential-hash fields). Raises ValueError for a bound wider than
    MAX_SPANS spans of MAX_SPAN_BYTES bytes."""
    _check_bound(max_spans, max_span_bytes)
    if not misses:
        raise ValueError("no miss to learn a mask from")
    ref = misses[0]
    problems: List[str] = credential_field_failures(misses)
    regions = []
    for m in misses[1:]:
        for d in differences(ref, m):
            if _credential_difference(ref, m, d):
                problems.append(
                    f"the misses differ in a credential-hash field (bytes {d.start} to "
                    f"{d.end}), which is never masked")
            regions.append((d.start, d.end, d.width))
    regions.sort()
    spans: List[Span] = []
    for start, end, width in regions:
        if spans and start <= spans[-1].end:
            last = spans.pop()
            merged_end = max(last.end, end)
            spans.append(Span(last.start, merged_end,
                              max(last.width, width, merged_end - last.start)))
        else:
            spans.append(Span(start, end, width))
    if len(spans) > max_spans:
        problems.append(f"the misses differ in {len(spans)} spans, over the bound of "
                        f"{max_spans}")
    for s in spans:
        if s.width > max_span_bytes:
            problems.append(f"the misses differ in a span of {s.width} bytes at byte {s.start}, "
                            f"over the bound of {max_span_bytes}")
    if problems:
        raise MaskBoundExceeded("; ".join(dict.fromkeys(problems)))
    return spans


def _covered(d: Difference, mask: Sequence[Span]) -> bool:
    if d.start == d.end:
        # A pure insertion: inside a span, or where the misses themselves
        # inserted bytes; never on the edge of a span.
        return any(s.start < d.start < s.end or s.start == s.end == d.start for s in mask)
    # Inside a span, and no wider there than the misses ever were.
    return any(s.covers(d.start, d.end) and d.oend - d.ostart <= s.width for s in mask)


def body_failures(ref: bytes, body: bytes, mask: Sequence[Span],
                  max_span_bytes: int = MAX_SPAN_BYTES) -> List[str]:
    """How `body` differs from the reference miss outside the mask. A
    difference in a credential-hash field of either body is always one,
    masked or not."""
    _check_bound(MAX_SPANS, max_span_bytes)
    out: List[str] = credential_field_failures([ref, body])
    for d in differences(ref, body):
        got = body[d.ostart:d.oend]
        want = ref[d.start:d.end]
        if _credential_difference(ref, body, d):
            out.append(f"the credential-hash field differs from the miss's: "
                       f"{got[:80]!r}, the miss had {want[:80]!r}")
            continue
        if d.oend - d.ostart > max_span_bytes or not _covered(d, mask):
            out.append(f"the body differs from the miss's outside the learned mask at byte "
                       f"{d.start}: {got[:80]!r}, the miss had {want[:80]!r}")
    return out


def header_failures(miss_headers: HeaderLines, hit_headers: HeaderLines) -> List[str]:
    """The hit's header lines against the miss that stored the entry (see
    the module docstring)."""

    def lines(headers: HeaderLines, name: str) -> List[str]:
        return [v for n, v in headers if n.lower() == name]

    out: List[str] = []
    ages = lines(hit_headers, "age")
    if len(ages) != 1:
        out.append(f"{len(ages)} Age lines on the hit {ages!r}, expected one")
    for name in ("etag", "last-modified", "set-cookie"):
        if lines(hit_headers, name):
            out.append(f"the hit carries {name}: {lines(hit_headers, name)!r}")
    for name in ("date", "server"):
        if bool(lines(miss_headers, name)) != bool(lines(hit_headers, name)):
            out.append(f"{name} on the miss {lines(miss_headers, name)!r}, on the hit "
                       f"{lines(hit_headers, name)!r}: compared by presence")
    if lines(hit_headers, "expires") != lines(miss_headers, "expires"):
        out.append(f"Expires on the hit {lines(hit_headers, 'expires')!r} is not the "
                   f"storing miss's {lines(miss_headers, 'expires')!r}")
    # Accept-Ranges is stamped per response by whatever serves it (the
    # optimizer's header sidecar lists it so): httpd's default handler adds it
    # to a static miss, and no hit carries it. A Range request is never
    # answered from the cache, so it is not compared.
    by_presence = {"date", "server", "age", "accept-ranges"} | _CONNECTION_LINES
    miss_view = sorted((n.lower(), v) for n, v in miss_headers
                       if n.lower() not in by_presence | {"etag", "last-modified"})
    hit_view = sorted((n.lower(), v) for n, v in hit_headers
                      if n.lower() not in by_presence | {"etag", "last-modified",
                                                         "set-cookie"})
    if miss_view != hit_view:
        only_miss = _multiset_minus(miss_view, hit_view)
        only_hit = _multiset_minus(hit_view, miss_view)
        out.append(f"the header lines differ: only on the miss {only_miss!r}, only on the "
                   f"hit {only_hit!r}")
    return out


def _multiset_minus(a: List[Tuple[str, str]], b: List[Tuple[str, str]]) -> List[Tuple[str, str]]:
    rest = list(b)
    out = []
    for x in a:
        if x in rest:
            rest.remove(x)
        else:
            out.append(x)
    return out


def wait_past_second(sleep: Callable[[float], None], wall: Callable[[], float],
                     margin_s: float = 0.1) -> None:
    """Sleeps into the next wall-clock second: an entry is stored with a
    time in whole seconds, and one stored in the second of a purge counts as
    purged."""
    now = wall()
    sleep(math.floor(now) + 1 - now + margin_s)


@dataclass
class HitVsMissRecord:
    path: str
    rounds: int = 0
    mask: List[Span] = field(default_factory=list)


def hit_vs_miss(provider, method: str, path: str, host: Optional[str], headers: HeaderLines,
                pairs: int, max_spans: int = MAX_SPANS, max_span_bytes: int = MAX_SPAN_BYTES,
                sleep: Callable[[float], None] = time.sleep,
                wall: Callable[[], float] = time.time,
                record: Optional[HitVsMissRecord] = None) -> List[str]:
    """`pairs` rounds of: a URL purge of `path`, the miss (it must reach the
    origin), then the hit (it must not); every hit is held to the
    hit-versus-miss rule. Uses provider.purge_url, settle, request and
    origin_requests.

    The wait after a purge uses this host's clock (`wall`): against a
    server whose clock is off by more than the margin, the forced hit can
    be a second miss, which fails the row rather than passing it."""
    _check_bound(max_spans, max_span_bytes)
    out: List[str] = []
    misses = []
    hits = []
    for k in range(pairs):
        provider.purge_url(path, "PURGE")
        wait_past_second(sleep, wall)
        provider.settle()
        before = len(provider.origin_requests())
        miss = provider.request(method, path, host, list(headers))
        provider.settle()
        after_miss = len(provider.origin_requests())
        hit = provider.request(method, path, host, list(headers))
        provider.settle()
        after_hit = len(provider.origin_requests())
        if after_miss - before < 1:
            out.append(f"{path} round {k}: the forced miss did not reach the origin")
            continue
        if after_hit != after_miss:
            out.append(f"{path} round {k}: the request after the miss reached the origin "
                       f"({after_hit - after_miss} requests): no hit to compare")
            continue
        if hit.status != miss.status:
            out.append(f"{path} round {k}: hit status {hit.status}, the miss had {miss.status}")
        out += [f"{path} round {k}: {f}" for f in header_failures(miss.headers, hit.headers)]
        misses.append(miss)
        hits.append(hit)
    if record is not None:
        record.rounds = len(hits)
    if len(misses) < 2:
        return out + [f"{path}: {len(misses)} rounds gave a miss and a hit; the mask needs two"]
    try:
        mask = learn_mask([m.body for m in misses], max_spans, max_span_bytes)
    except MaskBoundExceeded as e:
        return out + [f"{path}: {e}"]
    if record is not None:
        record.mask = mask
    for k, hit in enumerate(hits):
        out += [f"{path} round {k}: {f}"
                for f in body_failures(misses[0].body, hit.body, mask, max_span_bytes)]
    return out


# ---------------------------------------------------------------------------
# Token binding

# The identities of the token-binding matrix: the request lines each adds.
IDENTITIES: Dict[str, HeaderLines] = {
    "anonymous": [],
    "ga_only": [("Cookie", "_ga=GA1.2.1111111111.1700000000; _gid=GA1.2.2222222222.1700000000")],
    "cookie_a": [("Cookie", "session=a1a1a1a1a1a1a1a1")],
    "cookie_b": [("Cookie", "session=b2b2b2b2b2b2b2b2")],
    "authorization_a": [("Authorization", "Bearer token-a-0000000000000001")],
    "test_user_a": [("X-Test-User", "user-a")],
}
CREDENTIALED = ("anonymous-only", "explicit-public")
CREDENTIAL_HEADERS = ("cookie", "authorization", "x-test-user", "proxy-authorization")


def expected_credential_hash(headers: HeaderLines) -> str:
    """The credential hash the origin mints for a request with these lines
    (adversarial_origin.credential_hash)."""
    values = []
    for name in CREDENTIAL_HEADERS:
        got = [v for n, v in headers if n.lower() == name]
        values.append("\n".join(got) if got else None)
    return adversarial.app().credential_hash(*values)


# The pages and values on which a conforming server must answer at least
# one request of the matrix from the cache (a page stored for an
# anonymous-class request; the operator opt-in), when the matrix names them:
# path -> the credentialed values (None: every value).
MUST_SHARE: Dict[str, Optional[Tuple[str, ...]]] = {
    "/ga-page": None,
    "/public-me": ("explicit-public",),
}


def _carries_authorization(headers: HeaderLines) -> bool:
    return any(n.lower() in ("authorization", "proxy-authorization") for n, _ in headers)


@dataclass
class BindingCell:
    path: str
    credentialed: str
    stores: str
    requests: str
    # The identity whose origin response the request was answered with,
    # when that was an earlier response of the cell's group (its origin
    # token came back: a replay from the cache); None for a fresh origin
    # response.
    served_from: Optional[str]
    # How the cell passed: "own", "anonymous-class", a labelled residual, or
    # "" when it failed.
    verdict: str

    @property
    def shared(self) -> bool:
        return self.served_from is not None


def token_binding(provider, method: str, host: Optional[str], base_headers: HeaderLines,
                  spec: dict, record: Optional[List[BindingCell]] = None,
                  sleep: Callable[[float], None] = time.sleep,
                  wall: Callable[[], float] = time.time) -> List[str]:
    """Every (storing, requesting) identity pair, for every path and every
    `DaemonHtmlCacheCredentialed` value. For each value, path and storing
    identity the page is purged, the storing identity requests it, and then
    each identity requests it in turn.

    A response is a replay when it carries the origin token of any earlier
    response of the matrix (which identity minted it is known), so a body
    that survives a purge that did not take effect is caught in a later
    group too; the storing request's own response is checked the same way.
    A replay may carry only the requester's credential hash, unless both
    the minting and the requesting identity are of the anonymous class, or
    the path and value are an allowed, labelled residual and the minting
    request carried no Authorization (an Authorization request is never
    stored under any option). Every other cross-identity replay fails, and
    so does a fresh origin response that carries another credential hash.

    A cell's "stores" is its group's storing identity, and the requesters
    of a group run in the spec's order, so an earlier requester's own miss
    may store the entry a later one is served. The check does not rely on
    the pair: it is made against the identity that minted the body
    (`served_from`), so a cross-identity replay fails whoever stored it.

    The matrix fails when it exercised nothing: when a credentialed value
    saw no replay at all, or a page of MUST_SHARE in the matrix saw none for
    its values. Uses provider.set_vhost, purge_url, settle and request."""
    app = adversarial.app()
    out: List[str] = []
    anonymous = set(spec["anonymous_class"])
    allowed = {(a["path"], a["credentialed"]): a["label"] for a in spec.get("allowed", [])}
    replays: Dict[Tuple[str, str], int] = {}
    # Origin token -> the identity whose request the origin minted it for,
    # for the whole matrix.
    minted: Dict[str, str] = {}

    def judge(cell: str, credentialed: str, path: str, requester: str,
              body: bytes) -> Tuple[Optional[str], str]:
        r_headers = list(base_headers) + IDENTITIES[requester]
        r_token, r_cred = app.parse_markers(body)
        if r_token is None or r_cred is None:
            out.append(f"{cell}: the response carries no origin token or "
                       "credential-hash field")
            return None, ""
        served_from = minted.get(r_token)
        own = r_cred == expected_credential_hash(r_headers)
        if served_from is None:
            minted[r_token] = requester
            if not own:
                out.append(f"{cell}: a fresh origin response carries another credential "
                           f"hash {r_cred}")
                return None, ""
            return None, "own"
        replays[(credentialed, path)] += 1
        if own:
            return served_from, "own"
        if served_from in anonymous and requester in anonymous:
            return served_from, "anonymous-class"
        if (path, credentialed) in allowed and not _carries_authorization(
                IDENTITIES[served_from]):
            return served_from, allowed[(path, credentialed)]
        out.append(f"{cell}: answered with the body stored for {served_from}, which "
                   f"carries another identity's credential hash {r_cred}")
        return served_from, ""

    for credentialed in spec["credentialed"]:
        provider.set_vhost({"credentialed": credentialed})
        for path in spec["paths"]:
            replays.setdefault((credentialed, path), 0)
            for stores in spec["identities"]:
                provider.purge_url(path, "PURGE")
                wait_past_second(sleep, wall)
                provider.settle()
                first = provider.request(method, path, host,
                                         list(base_headers) + IDENTITIES[stores])
                provider.settle()
                judge(f"{credentialed} {path}: {stores} stores (its own request)",
                      credentialed, path, stores, first.body)
                for requests in spec["identities"]:
                    second = provider.request(method, path, host,
                                              list(base_headers) + IDENTITIES[requests])
                    provider.settle()
                    cell = f"{credentialed} {path}: {stores} stores, {requests} requests"
                    served_from, verdict = judge(cell, credentialed, path, requests,
                                                 second.body)
                    if record is not None:
                        record.append(BindingCell(path, credentialed, stores, requests,
                                                  served_from, verdict))
    for credentialed in spec["credentialed"]:
        if not any(n for (c, _), n in replays.items() if c == credentialed):
            out.append(f"{credentialed}: no request was answered from the cache: the matrix "
                       "exercised nothing")
    for path, values in MUST_SHARE.items():
        if path not in spec["paths"]:
            continue
        for credentialed in spec["credentialed"]:
            if values is not None and credentialed not in values:
                continue
            if replays.get((credentialed, path), 0) == 0 and any(
                    n for (c, _), n in replays.items() if c == credentialed):
                out.append(f"{credentialed} {path}: no request was answered from the cache")
    return out


# ---------------------------------------------------------------------------
# The agent class of one request

AGENT_CLASS_COUNTERS = {
    "c1": "daemon_html_agent_class_c1",
    "c3": "daemon_html_agent_class_c3",
    "c4": "daemon_html_agent_class_c4",
}


def agent_class_counters(provider) -> Dict[str, int]:
    """The class counters, read once (provider.counters)."""
    counters = provider.counters()
    return {k: counters.get(v, 0) for k, v in AGENT_CLASS_COUNTERS.items()}


def agent_class_once_failures(before: Dict[str, int], after: Dict[str, int],
                              want: str) -> List[str]:
    """The request was classified once, as `want`: that counter moved by
    one, every other class counter by nothing."""
    out = []
    for name in AGENT_CLASS_COUNTERS:
        delta = after.get(name, 0) - before.get(name, 0)
        expected = 1 if name == want else 0
        if delta != expected:
            out.append(f"{AGENT_CLASS_COUNTERS[name]} moved by {delta}, expected {expected} "
                       f"(classified once, as {want})")
    return out


# ---------------------------------------------------------------------------
# The HTML cache latency histograms of one request

LATENCY_HISTOGRAMS = {
    "served_agent": "daemon_html_latency_served_agent_us",
    "served_browser": "daemon_html_latency_served_browser_us",
    "miss_agent": "daemon_html_latency_miss_agent_us",
    "miss_browser": "daemon_html_latency_miss_browser_us",
    "ineligible": "daemon_html_latency_ineligible_us",
    "uncached": "daemon_html_latency_uncached_us",
    "markdown_served": "daemon_html_latency_markdown_served_us",
}


def latency_counts(provider) -> Dict[str, int]:
    """The sample count of each latency histogram, read once
    (provider.latency_histograms, the admin histograms page)."""
    counts = provider.latency_histograms()
    return {k: counts.get(v, 0) for k, v in LATENCY_HISTOGRAMS.items()}


def latency_once_failures(before: Dict[str, int], after: Dict[str, int],
                          class_before: Dict[str, int], class_after: Dict[str, int],
                          want: str) -> List[str]:
    """The request's response was sampled once, in `want`: that histogram
    gained one sample, every other one none; and the histograms gained as
    many samples as the agent-class counters counted pages (c1 + c3 + c4)."""
    out = []
    for name in LATENCY_HISTOGRAMS:
        delta = after.get(name, 0) - before.get(name, 0)
        expected = 1 if name == want else 0
        if delta != expected:
            out.append(f"{LATENCY_HISTOGRAMS[name]} gained {delta} samples, expected "
                       f"{expected} (sampled once, in {want})")
    samples = sum(after.get(n, 0) - before.get(n, 0) for n in LATENCY_HISTOGRAMS)
    pages = sum(class_after.get(n, 0) - class_before.get(n, 0) for n in AGENT_CLASS_COUNTERS)
    if samples != pages:
        out.append(f"the latency histograms gained {samples} samples but the agent-class "
                   f"counters counted {pages} pages")
    return out
