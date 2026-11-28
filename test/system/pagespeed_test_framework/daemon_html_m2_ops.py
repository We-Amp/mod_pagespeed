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


def learn_mask(misses: Sequence[bytes], max_spans: int = MAX_SPANS,
               max_span_bytes: int = MAX_SPAN_BYTES) -> List[Span]:
    """The spans of misses[0] where any later miss differs from it, merged
    where they touch. Raises MaskBoundExceeded when that takes more than
    `max_spans` spans, a span wider than `max_span_bytes`, or a span over a
    credential-hash field."""
    if not misses:
        raise ValueError("no miss to learn a mask from")
    ref = misses[0]
    regions = sorted(
        (d.start, d.end, d.width) for m in misses[1:] for d in differences(ref, m))
    spans: List[Span] = []
    for start, end, width in regions:
        if spans and start <= spans[-1].end:
            last = spans.pop()
            merged_end = max(last.end, end)
            spans.append(Span(last.start, merged_end,
                              max(last.width, width, merged_end - last.start)))
        else:
            spans.append(Span(start, end, width))
    problems: List[str] = []
    fields = credential_fields(ref)
    for s in spans:
        if _touches(s.start, s.end, fields):
            problems.append(
                f"the misses differ in the credential-hash field (bytes {s.start} to "
                f"{s.end}), which is never masked")
    if len(spans) > max_spans:
        problems.append(f"the misses differ in {len(spans)} spans, over the bound of "
                        f"{max_spans}")
    wide = [s for s in spans if s.width > max_span_bytes]
    for s in wide:
        problems.append(f"the misses differ in a span of {s.width} bytes at byte {s.start}, "
                        f"over the bound of {max_span_bytes}")
    if problems:
        raise MaskBoundExceeded("; ".join(problems))
    return spans


def body_failures(ref: bytes, body: bytes, mask: Sequence[Span],
                  max_span_bytes: int = MAX_SPAN_BYTES) -> List[str]:
    """How `body` differs from the reference miss outside the mask. A
    difference in a credential-hash field is always one, masked or not."""
    out: List[str] = []
    fields = credential_fields(ref)
    for d in differences(ref, body):
        got = body[d.ostart:d.oend]
        want = ref[d.start:d.end]
        if _touches(d.start, d.end, fields):
            out.append(f"the credential-hash field differs from the miss's: "
                       f"{got[:80]!r}, the miss had {want[:80]!r}")
            continue
        if d.oend - d.ostart > max_span_bytes or not any(
                s.covers(d.start, d.end) for s in mask):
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
    by_presence = {"date", "server", "age"} | _CONNECTION_LINES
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
    origin_requests."""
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
    if out:
        return out
    try:
        mask = learn_mask([m.body for m in misses], max_spans, max_span_bytes)
    except MaskBoundExceeded as e:
        return [f"{path}: {e}"]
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


@dataclass
class BindingCell:
    path: str
    credentialed: str
    stores: str
    requests: str
    # The request was answered with the storing request's body (same origin
    # token) or without reaching the origin.
    shared: bool
    # How the cell passed: "own", "anonymous-class", a labelled residual, or
    # "" when it failed.
    verdict: str


def token_binding(provider, method: str, host: Optional[str], base_headers: HeaderLines,
                  spec: dict, record: Optional[List[BindingCell]] = None) -> List[str]:
    """Every (storing, requesting) identity pair, for every path and every
    `DaemonHtmlCacheCredentialed` value: the storing identity's request, then
    the requesting identity's. A response answered with the stored body (its
    origin token is the storing response's, or the request never reached
    the origin) may carry only the requester's credential hash, unless both
    identities are of the anonymous class, or the path and value are an
    allowed, labelled residual. Each cell uses a URL of its own (a query the
    origin ignores), so no cell reads another's entry. Uses
    provider.set_vhost, settle, request and origin_requests.

    A matrix in which no cell shared fails: it exercised nothing."""
    app = adversarial.app()
    out: List[str] = []
    anonymous = set(spec["anonymous_class"])
    allowed = {(a["path"], a["credentialed"]): a["label"] for a in spec.get("allowed", [])}
    shares = 0
    n = 0
    for credentialed in spec["credentialed"]:
        provider.set_vhost({"credentialed": credentialed})
        for path in spec["paths"]:
            for stores in spec["identities"]:
                for requests in spec["identities"]:
                    n += 1
                    sep = "&" if "?" in path else "?"
                    url = f"{path}{sep}tb={n}"
                    s_headers = list(base_headers) + IDENTITIES[stores]
                    r_headers = list(base_headers) + IDENTITIES[requests]
                    provider.settle()
                    first = provider.request(method, url, host, s_headers)
                    provider.settle()
                    before = len(provider.origin_requests())
                    second = provider.request(method, url, host, r_headers)
                    provider.settle()
                    reached = len(provider.origin_requests()) - before
                    s_token, _ = app.parse_markers(first.body)
                    r_token, r_cred = app.parse_markers(second.body)
                    shared = reached == 0 or (r_token is not None and r_token == s_token)
                    cell = f"{credentialed} {path}: {stores} stores, {requests} requests"
                    verdict = "own"
                    if r_cred is None:
                        out.append(f"{cell}: the response carries no credential-hash field")
                        verdict = ""
                    elif shared and r_cred != expected_credential_hash(r_headers):
                        if stores in anonymous and requests in anonymous:
                            verdict = "anonymous-class"
                        elif (path, credentialed) in allowed:
                            verdict = allowed[(path, credentialed)]
                        else:
                            out.append(f"{cell}: the response carries another identity's "
                                       f"credential hash {r_cred} (the stored body)")
                            verdict = ""
                    shares += shared
                    if record is not None:
                        record.append(BindingCell(path, credentialed, stores, requests,
                                                  shared, verdict))
    if shares == 0:
        out.append("no cell was answered from the cache: the matrix exercised nothing")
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
