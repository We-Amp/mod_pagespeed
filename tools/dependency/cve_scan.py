#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Vendored-C/C++ CVE matcher.

Modeled on envoyproxy/envoy's tools/dependency/ CVE scanner: instead of feeding
synthetic CPEs into grype (which cannot match source-built Bazel deps and lacks
per-dep date filtering), we

  1. take the dep list + pinned versions from generate-sbom.py's
     cpp_dep_pins() (read from the build files — versions never drift),
  2. read each dep's curated CPE + release_date from cpe-map.yaml,
  3. query the NVD 2.0 CVE feed by `virtualMatchString` (CPE with wildcard
     version) and CACHE the raw response per CPE,
  4. keep only CVEs PUBLISHED AFTER the pinned version's release_date and at or
     above a severity threshold (default: CVSS >= 4.0, i.e. medium+),
     and, last of the NVD steps, drop a CVE whose NVD configurations for the
     dep's CPE exclude the pinned version by a version RANGE
     (nvd_range_verdict: listed in an "outside NVD's affected range" section
     with the excluding bounds, never silently). A record that lists only
     exact versions, a range or pin that cannot be compared, a negated node,
     or an upstream feed (step 5) that lists the pin as affected keeps the
     CVE, with a note. This trusts NVD's ranges where they exclude the pin;
     wrong or incomplete NVD data is not caught here (grype reads the same
     ranges), only by the upstream feed and the OSV-by-commit source,
  5. minus CVEs the dep's own authoritative OSV feed (cpe-map.yaml `osv_feed`,
     e.g. curl's https://curl.se/docs/vuln.json) records as FIXED at or before
     the pinned version — reported in a separate "fixed in pin per upstream
     feed" section, never silently dropped,
  6. minus the cve-ignore.yaml suppression list (each entry justified; an entry
     with `fixed_in` applies only while the pinned version is >= fixed_in),
  7. plus the OSV.dev records for the pinned COMMIT (cpe-map.yaml `osv_git`):
     OSV's GIT ecosystem lists a record against a commit when the commit is
     inside the record's affected range. This is BEST-EFFORT coverage of what
     NVD's CPE search misses (deps with no CPE, CVEs NVD has not analysed
     yet): OSV lists a commit only where some record carries git ranges for
     that repository, and for several deps (libwebp, nginx, aom, giflib,
     protobuf) old tags with known CVEs returned no records at all. No
     records is therefore not evidence of no vulnerabilities. A record whose
     id or CVE alias the NVD path REPORTED or RETIRED for the dep (a finding,
     fixed in pin, an applied cve-ignore.yaml entry) is left to steps 1-6; a
     CVE NVD lists but dropped (rejected, unscored, below the floor, before
     release_date) is still evaluated from OSV. The rest pass the severity
     floor, the upstream feed and cve-ignore.yaml (by CVE alias), and
     osv-ignore.yaml (exact pin only).

OSV severity: the record's CVSS v3 vector gives the score; without one, its
severity label (OSS-Fuzz / GitHub advisory) is used; without either (a CVSS
v4-only or unscored record) the record is gated as HIGH, and the report names
every record gated that way.

Why step 5: NVD publishes upstream advisories days after the upstream release,
so a CVE fixed BY the pinned release is PUBLISHED after its release_date and the
date filter keeps it. The upstream feed is the authority on which versions
carry the fix, so it retires those findings without a hand-written suppression
per CVE. If the feed is missing from the snapshot or cannot be parsed, the
scanner falls back to the NVD findings (+ ignore list) and says so.

Report-only (v1): exits 0 by default. A per-dep findings table is printed and a
machine-readable JSON report is written (default: tools/dependency/.cve-cache/
report.json, gitignored). The completeness gate (validate-deps.py) is the
blocking part. Pass --fail-on <severity> to flip to blocking (the per-PR ratchet
— see the workflow).

Data sources (in priority order, controlled by flags):
  * --snapshot <file>  read the committed compact NVD snapshot
                       (tools/dependency/nvd-snapshot.json). This is the
                       PER-PR path: offline, fast (seconds), reproducible — a
                       PR scanned today and re-run tomorrow gives the same
                       result unless the committed snapshot changed.
  * --offline          read only the per-CPE .cve-cache/ (legacy local cache).
  * (default / --refresh)  hit NVD live, populating .cve-cache/. This is the
                       DAILY-CRON path that also REBUILDS the snapshot via
                       --build-snapshot.

NVD politeness: unauthenticated callers get ~5 req / 30s. We cache aggressively
and sleep between live requests. Set NVD_API_KEY to raise the limit.

Usage:
    tools/dependency/cve_scan.py                  # scan all deps, use cache
    tools/dependency/cve_scan.py --refresh        # ignore cache, re-fetch NVD
    tools/dependency/cve_scan.py --dep curl --dep libpng   # subset
    tools/dependency/cve_scan.py --severity high  # raise threshold
    tools/dependency/cve_scan.py --offline        # .cve-cache only, never hit NVD
    tools/dependency/cve_scan.py --snapshot tools/dependency/nvd-snapshot.json
    tools/dependency/cve_scan.py --refresh --build-snapshot   # daily cron
    tools/dependency/cve_scan.py --json report.json --fail-on high  # blocking
"""

import argparse
import json
import os
import re
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from datetime import datetime, timezone

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
DEP_DIR = os.path.join(TOOLS_DIR, "dependency")
CPE_MAP_PATH = os.path.join(DEP_DIR, "cpe-map.yaml")
IGNORE_PATH = os.path.join(DEP_DIR, "cve-ignore.yaml")
OSV_IGNORE_PATH = os.path.join(DEP_DIR, "osv-ignore.yaml")
CACHE_DIR = os.path.join(DEP_DIR, ".cve-cache")
DEFAULT_REPORT = os.path.join(CACHE_DIR, "report.json")
# Committed, compact, reproducible NVD mirror the per-PR job scans offline.
SNAPSHOT_PATH = os.path.join(DEP_DIR, "nvd-snapshot.json")
# Schema 2 = schema 1 + the optional top-level `osv_feeds` map. A schema-1 file
# still loads (it simply carries no feeds, so every dep falls back to NVD-only).
SNAPSHOT_SCHEMA = 3
SNAPSHOT_SCHEMAS_READABLE = (1, 2, 3)
# Age of the committed snapshot (its `generated` stamp) that the --snapshot
# scan tolerates. Past the warning age the scan still runs but says the mirror
# is getting old; past the maximum age it refuses to run (exit 2), because an
# old mirror cannot report a CVE published after it was built and the gate
# would pass on stale data. The fix in both cases is to merge a refreshed
# snapshot (--refresh --build-snapshot).
SNAPSHOT_WARN_AGE_DAYS = 14
SNAPSHOT_MAX_AGE_DAYS = 30
# A stamp further in the future than this (clock skew allowance) is not
# trusted: it would otherwise read as a fresh snapshot forever.
SNAPSHOT_FUTURE_SKEW_DAYS = 1

NVD_API = "https://services.nvd.nist.gov/rest/json/cves/2.0"
OSV_QUERY_API = "https://api.osv.dev/v1/query"
OSV_SLEEP_SECONDS = 0.5
# An OSV.dev query is retried on a transient error (HTTP 429 or 5xx, a
# timeout, a network error) this many times in all, with exponential backoff.
OSV_QUERY_ATTEMPTS = 4
OSV_BACKOFF_BASE_SECONDS = 2.0
GITHUB_API = "https://api.github.com"
# NVD asks unauthenticated callers to keep to ~5 requests per rolling 30s.
NVD_SLEEP_SECONDS = 7.0
NVD_PAGE_SIZE = 2000  # NVD 2.0 max resultsPerPage
# NVD rate-limits (HTTP 429) and intermittently 503s. Without backoff a single
# 429 used to drop a CPE silently from the rebuilt snapshot (the 19->4->0
# degradation incident). Retry with exponential backoff, honoring Retry-After.
NVD_MAX_RETRIES = 6
NVD_BACKOFF_BASE_SECONDS = 8.0

SEVERITY_FLOOR = {"low": 0.1, "medium": 4.0, "high": 7.0, "critical": 9.0}

# ---------------------------------------------------------------------------
# Reuse generate-sbom.py's enumeration + version resolution so the matcher and
# the SBOM can never disagree about which deps exist or what version is
# pinned. This file is shared, byte for byte, with other repositories; what is
# specific to a repository comes from its generate-sbom.py: cpp_dep_pins()
# and CVE_SCAN_PRODUCT.
# ---------------------------------------------------------------------------
sys.path.insert(0, TOOLS_DIR)
import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "generate_sbom", os.path.join(TOOLS_DIR, "generate-sbom.py")
)
_gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_gen)


PRODUCT = _gen.CVE_SCAN_PRODUCT
USER_AGENT = f"{PRODUCT}-cve-scan"


def load_cpp_deps():
    """Return [(name, version)] for every C++ dep, from generate-sbom.py."""
    return list(_gen.cpp_dep_pins())


# ---------------------------------------------------------------------------
# Minimal YAML reader (no PyYAML dep on CI runners). Handles exactly the shape
# of cpe-map.yaml and cve-ignore.yaml: a top-level mapping key, nested mappings,
# scalar string values (quoted or bare), comments, and `[]` empty lists.
# ---------------------------------------------------------------------------
def _strip(val):
    """Return a scalar value, dropping any trailing `# comment`.

    Honors quotes: a `#` inside a quoted string is kept; an unquoted trailing
    `#` (preceded by whitespace) starts a comment.
    """
    val = val.strip()
    if val and val[0] in "\"'":
        quote = val[0]
        end = val.find(quote, 1)
        if end != -1:
            return val[1:end]
        return val[1:]
    # Bare scalar: strip an inline comment (whitespace then #).
    hash_idx = val.find("#")
    if hash_idx != -1:
        # Only treat as comment if preceded by whitespace or at start.
        if hash_idx == 0 or val[hash_idx - 1].isspace():
            val = val[:hash_idx]
    return val.strip()


def load_cpe_map(path=CPE_MAP_PATH):
    """Parse cpe-map.yaml -> {dep_name: {cpe, release_date, justification?}}."""
    deps = {}
    cur = None
    in_deps = False
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            indent = len(line) - len(line.lstrip())
            stripped = line.strip()
            if indent == 0:
                in_deps = stripped.rstrip(":") == "deps"
                cur = None
                continue
            if not in_deps:
                continue
            if indent == 2 and stripped.endswith(":") and ":" == stripped[-1]:
                cur = stripped[:-1].strip()
                deps[cur] = {}
                continue
            if indent >= 4 and cur is not None and ":" in stripped:
                key, _, value = stripped.partition(":")
                deps[cur][key.strip()] = _strip(value)
    return deps


def cpe_names(meta):
    """The CPE names a cpe-map.yaml entry is queried under: `cpe` first, then
    each of `cpe_aliases` (a comma- or space-separated list of further
    `cpe:2.3:a:vendor:product` names NVD files the same library under), in
    order, without repeats. Empty for "N/A" or no cpe."""
    meta = meta or {}
    out = []
    primary = meta.get("cpe") or ""
    if primary and primary != "N/A":
        out.append(primary)
    for alias in re.split(r"[,\s]+", meta.get("cpe_aliases") or ""):
        if alias and alias not in out:
            out.append(alias)
    return out


def load_ignores(path=IGNORE_PATH):
    """Parse cve-ignore.yaml -> {(cve, dep): entry}.

    `entry` is the entry's field dict (cve, dep, justification, and the optional
    reference / expires / fixed_in / pinned_version). Enforces that every entry carries a
    non-empty justification.
    """
    ignores = {}
    cur = None
    in_ignores = False
    errors = []
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            stripped = line.strip()
            if stripped in ("ignores:", "ignores: []"):
                in_ignores = True
                continue
            if not in_ignores:
                continue
            if stripped.startswith("- "):
                if cur is not None:
                    _finish_ignore(cur, ignores, errors)
                cur = {}
                stripped = stripped[2:].strip()
            if ":" in stripped:
                key, _, value = stripped.partition(":")
                if cur is not None:
                    cur[key.strip()] = _strip(value)
    if cur is not None:
        _finish_ignore(cur, ignores, errors)
    if errors:
        for e in errors:
            print(f"ERROR (cve-ignore.yaml): {e}", file=sys.stderr)
        sys.exit(1)
    return ignores


def _finish_ignore(entry, ignores, errors):
    cve = entry.get("cve")
    dep = entry.get("dep")
    just = entry.get("justification")
    if not cve or not dep:
        errors.append(f"ignore entry missing cve/dep: {entry}")
        return
    if not just:
        errors.append(f"ignore entry for {cve} ({dep}) has no justification "
                      "(justification is MANDATORY)")
        return
    ignores[(cve, dep)] = entry


def load_osv_ignores(path=OSV_IGNORE_PATH):
    """Parse osv-ignore.yaml -> {(id, dep): entry}.

    Same shape as cve-ignore.yaml, keyed by the OSV record id (`id:`). Every
    entry needs a justification and a `pinned_version`: it applies only while
    the dep's pinned version is exactly that string. A missing file is an
    empty list.
    """
    out = {}
    if not os.path.exists(path):
        return out
    cur, inside, errors = None, False, []

    def finish(entry):
        oid, dep = entry.get("id"), entry.get("dep")
        if not oid or not dep:
            errors.append(f"entry missing id/dep: {entry}")
        elif not entry.get("justification"):
            errors.append(f"entry for {oid} ({dep}) has no justification "
                          "(justification is MANDATORY)")
        elif not entry.get("pinned_version"):
            errors.append(f"entry for {oid} ({dep}) has no pinned_version "
                          "(MANDATORY: the entry holds for one pin only)")
        else:
            out[(oid, dep)] = entry

    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            stripped = line.strip()
            if stripped in ("ignores:", "ignores: []"):
                inside = True
                continue
            if not inside:
                continue
            if stripped.startswith("- "):
                if cur is not None:
                    finish(cur)
                cur = {}
                stripped = stripped[2:].strip()
            if ":" in stripped and cur is not None:
                key, _, value = stripped.partition(":")
                cur[key.strip()] = _strip(value)
    if cur is not None:
        finish(cur)
    if errors:
        for e in errors:
            print(f"ERROR (osv-ignore.yaml): {e}", file=sys.stderr)
        sys.exit(1)
    return out


# ---------------------------------------------------------------------------
# NVD fetch + cache
# ---------------------------------------------------------------------------
class NvdUnreachable(RuntimeError):
    """Raised when NVD cannot be reached / refresh cannot complete.

    Distinct from a generic RuntimeError (e.g. the no-shrink guard tripping on a
    real data regression) so the daily REPORT-ONLY job can soft-skip on a
    transient upstream outage (rate-limit/503/network) without reddening, while
    genuine logic errors still fail loudly. Subclasses RuntimeError so any caller
    that already fails closed on RuntimeError keeps that behavior. main() maps
    ONLY this exception to exit code 3 (NVD unreachable / refresh skipped).
    """


def cache_path(cpe):
    safe = cpe.replace(":", "_").replace("*", "x").replace("/", "_")
    return os.path.join(CACHE_DIR, f"nvd_{safe}.json")


def _nvd_get(url, headers):
    """GET an NVD URL, retrying on 429/503 with exponential backoff.

    Raises NvdUnreachable after NVD_MAX_RETRIES so a persistently-failing fetch
    surfaces as a distinct, recognizable error (caller fails closed / the daily
    report-only job soft-skips) rather than silently dropping a CPE.
    """
    last_exc = None
    for attempt in range(NVD_MAX_RETRIES):
        req = urllib.request.Request(url, headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                return json.loads(resp.read().decode())
        except urllib.error.HTTPError as exc:
            last_exc = exc
            if exc.code not in (429, 503):
                raise
            retry_after = exc.headers.get("Retry-After") if exc.headers else None
            try:
                delay = float(retry_after) if retry_after else None
            except ValueError:
                delay = None
            if delay is None:
                delay = NVD_BACKOFF_BASE_SECONDS * (2 ** attempt)
            print(f"  NVD {exc.code} for {url} — retry {attempt + 1}/"
                  f"{NVD_MAX_RETRIES} in {delay:.0f}s", file=sys.stderr)
            time.sleep(delay)
        except urllib.error.URLError as exc:
            last_exc = exc
            delay = NVD_BACKOFF_BASE_SECONDS * (2 ** attempt)
            print(f"  NVD network error for {url} ({exc}) — retry "
                  f"{attempt + 1}/{NVD_MAX_RETRIES} in {delay:.0f}s",
                  file=sys.stderr)
            time.sleep(delay)
    raise NvdUnreachable(f"NVD fetch failed after {NVD_MAX_RETRIES} retries: "
                         f"{url} ({last_exc})")


def fetch_nvd(cpe, refresh=False, offline=False):
    """Fetch all CVEs for a CPE (virtualMatchString), cached per CPE.

    Returns the list of NVD `vulnerabilities` objects.
    """
    cp = cache_path(cpe)
    if not refresh and os.path.exists(cp):
        with open(cp) as f:
            return json.load(f)["vulnerabilities"]
    if offline:
        raise RuntimeError(f"--offline and no cache for {cpe} ({cp})")

    os.makedirs(CACHE_DIR, exist_ok=True)
    match = cpe + ":*:*:*:*:*:*:*:*" if cpe.count(":") == 4 else cpe
    headers = {}
    api_key = os.environ.get("NVD_API_KEY")
    if api_key:
        headers["apiKey"] = api_key

    vulns = []
    start = 0
    while True:
        params = urllib.parse.urlencode({
            "virtualMatchString": match,
            "resultsPerPage": NVD_PAGE_SIZE,
            "startIndex": start,
        })
        url = f"{NVD_API}?{params}"
        data = _nvd_get(url, headers)
        vulns.extend(data.get("vulnerabilities", []))
        total = data.get("totalResults", 0)
        start += data.get("resultsPerPage", 0)
        if start >= total or not data.get("resultsPerPage"):
            break
        time.sleep(NVD_SLEEP_SECONDS)

    payload = {
        "cpe": cpe,
        "virtualMatchString": match,
        "fetched": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "totalResults": len(vulns),
        "vulnerabilities": vulns,
    }
    with open(cp, "w") as f:
        json.dump(payload, f)
    time.sleep(NVD_SLEEP_SECONDS)
    return vulns


# ---------------------------------------------------------------------------
# Versions + upstream OSV feeds
# ---------------------------------------------------------------------------
def parse_version(text):
    """Parse a dotted-numeric version ("8.22.0", "v1.2") -> comparable tuple.

    Trailing zero components are dropped so "8.22" == "8.22.0". Returns None for
    anything that is not purely dotted numerics (commit hashes, "2.1.12-stable",
    dates with dashes, ...): such a version cannot be ordered, so every rule
    that needs an ordering treats it as "unknown" and fails safe (the finding
    stands). OSV's special `introduced: "0"` parses to (0,) -> ().
    """
    if not isinstance(text, str):
        return None
    t = text.strip()
    if t[:1] in ("v", "V"):
        t = t[1:]
    parts = t.split(".")
    if not t or any(not p.isdigit() for p in parts):
        return None
    nums = [int(p) for p in parts]
    while nums and nums[-1] == 0:
        nums.pop()
    return tuple(nums)


class OsvFeedError(RuntimeError):
    """An upstream OSV feed is missing, unreachable or not in the OSV shape.

    Never fatal: the scanner falls back to NVD-only findings for that dep.
    """


OSV_RANGE_TYPES = ("SEMVER", "ECOSYSTEM")
OSV_EVENT_KINDS = ("introduced", "fixed", "last_affected")


def minimize_osv_feed(raw):
    """Prune a raw OSV feed (a JSON array of OSV records) to what we read.

    Per record: `id`, the CVE ids it covers (`aliases`, plus `id` itself if it
    is a CVE id), and every SEMVER/ECOSYSTEM range's events (introduced / fixed
    / last_affected). GIT ranges, `versions` lists, credits and prose are
    dropped. Records with no CVE id are dropped. Deterministic: records sorted
    by id, aliases sorted, event order preserved (it carries meaning on ties).
    Raises OsvFeedError if the payload is not an OSV array.
    """
    if not isinstance(raw, list):
        raise OsvFeedError("OSV feed is not a JSON array of records")
    out = []
    for rec in raw:
        if not isinstance(rec, dict):
            raise OsvFeedError("OSV feed record is not an object")
        rid = rec.get("id", "")
        aliases = rec.get("aliases") or []
        if not isinstance(aliases, list):
            raise OsvFeedError(f"OSV record {rid}: aliases is not a list")
        cves = {a for a in aliases if isinstance(a, str) and a.startswith("CVE-")}
        if isinstance(rid, str) and rid.startswith("CVE-"):
            cves.add(rid)
        if not cves:
            continue
        ranges = []
        affected = rec.get("affected") or []
        if not isinstance(affected, list):
            raise OsvFeedError(f"OSV record {rid}: affected is not a list")
        for aff in affected:
            if not isinstance(aff, dict):
                raise OsvFeedError(f"OSV record {rid}: affected[] not an object")
            for rng in aff.get("ranges") or []:
                if not isinstance(rng, dict) or rng.get("type") not in OSV_RANGE_TYPES:
                    continue
                events = []
                for ev in rng.get("events") or []:
                    if not isinstance(ev, dict):
                        raise OsvFeedError(f"OSV record {rid}: event not an object")
                    for kind in OSV_EVENT_KINDS:
                        if kind in ev:
                            events.append({kind: str(ev[kind])})
                ranges.append({"type": rng["type"], "events": events})
        out.append({"id": rid, "aliases": sorted(cves), "ranges": ranges})
    if not out:
        raise OsvFeedError("OSV feed carries no CVE-aliased records")
    out.sort(key=lambda r: r["id"])
    return out


def osv_index(entries):
    """Minimized feed entries -> {CVE id: [entry, ...]}.

    Raises OsvFeedError if the (snapshot-stored) entries are malformed, so a
    corrupted snapshot feed falls back instead of crashing or passing.
    """
    if not isinstance(entries, list) or not entries:
        raise OsvFeedError("feed entries missing or empty")
    idx = {}
    for e in entries:
        if (not isinstance(e, dict) or not isinstance(e.get("aliases"), list)
                or not isinstance(e.get("ranges"), list)):
            raise OsvFeedError("malformed feed entry in snapshot")
        for cve in e["aliases"]:
            idx.setdefault(cve, []).append(e)
    return idx


def osv_fixed_in_pin(entries, pinned):
    """Return the fix version if the feed shows `pinned` is FIXED, else None.

    OSV range semantics (ossf.github.io/osv-schema, "Evaluation"): walk a
    range's events in version order; `introduced` <= v marks v affected,
    `fixed` <= v marks it not affected, `last_affected` < v marks it not
    affected. Events at the same version keep the feed's order (curl writes an
    empty interval as introduced X, fixed X).

    Returns the highest `fixed` version <= pinned ONLY when every usable range
    of every record for this CVE leaves `pinned` NOT affected and at least one
    `fixed` event is <= pinned. That is stricter than "some fixed <= pinned":
    curl backports fixes (e.g. fixed 8.20.1 on the 8.20 branch while 8.21.0 is
    still affected), so a lower fixed event alone proves nothing. Anything the
    rule cannot order (unparseable pin or event version, no usable range)
    returns None: the finding stands.
    """
    pv = parse_version(pinned)
    if pv is None or not entries:
        return None
    best = None
    for e in entries:
        for rng in e.get("ranges", []):
            walked = []
            for ev in rng.get("events", []):
                (kind, raw), = ev.items()
                ver = parse_version(raw)
                if ver is None:
                    return None  # an event we cannot order: can't prove fixed
                walked.append((ver, kind, raw))
            if not walked:
                continue
            walked.sort(key=lambda w: w[0])  # stable: ties keep feed order
            affected = False
            for ver, kind, _ in walked:
                if kind == "introduced" and pv >= ver:
                    affected = True
                elif kind == "fixed" and pv >= ver:
                    affected = False
                elif kind == "last_affected" and pv > ver:
                    affected = False
            if affected:
                return None
            for ver, kind, raw in walked:
                if kind == "fixed" and ver <= pv and (best is None or ver > best[0]):
                    best = (ver, raw)
    return best[1] if best else None


def osv_cache_path(url):
    safe = "".join(ch if ch.isalnum() else "_" for ch in url)
    return os.path.join(CACHE_DIR, f"osv_{safe}.json")


def fetch_osv_feed(url, refresh=False, offline=False):
    """Fetch an upstream OSV feed (cached raw under .cve-cache/) -> minimized.

    Raises OsvFeedError on any failure (network, HTTP, JSON, shape).
    """
    cp = osv_cache_path(url)
    raw = None
    if not refresh and os.path.exists(cp):
        try:
            with open(cp) as f:
                raw = json.load(f)
        except (OSError, ValueError):
            raw = None
    if raw is None:
        if offline:
            raise OsvFeedError(f"--offline and no cache for {url}")
        req = urllib.request.Request(
            url, headers={"User-Agent": USER_AGENT})
        try:
            with urllib.request.urlopen(req, timeout=60) as resp:
                raw = json.loads(resp.read().decode())
        except (urllib.error.URLError, OSError, ValueError) as exc:
            raise OsvFeedError(f"fetch {url}: {exc}") from exc
        os.makedirs(CACHE_DIR, exist_ok=True)
        with open(cp, "w") as f:
            json.dump(raw, f)
    return minimize_osv_feed(raw)


# ---------------------------------------------------------------------------
# Compact, committed NVD snapshot (the reproducible per-PR mirror).
#
# A raw NVD vulnerability object is large (configurations, references, weaknesses,
# CVSS vector strings, multi-language descriptions, change history). The matcher
# only ever reads, per vuln:
#   cve.id, cve.vulnStatus, cve.published, cve.descriptions[lang=en].value,
#   and the *first* CVSS metric under cvssMetricV31/V30/V40/V2 (baseScore +
#   baseSeverity).  minimize_vuln() prunes to exactly that, preserving the SAME
#   nested shape so scan()/cve_severity()/cve_published()/cve_description() run
#   byte-for-byte identically whether fed live, .cve-cache, or the snapshot.
#
# The file is deterministic (sorted CPE keys, vulns sorted by CVE id, sorted JSON
# keys, trailing newline) so the daily-cron diff is clean and a re-run reproduces
# the exact same findings unless the snapshot content actually changed.
# ---------------------------------------------------------------------------
# ---------------------------------------------------------------------------
# OSV.dev by commit (cpe-map.yaml `osv_git` + `osv_ref`)
# ---------------------------------------------------------------------------
class OsvUnreachable(NvdUnreachable):
    """OSV.dev or a dep's git remote could not be reached during a refresh.

    A subclass of NvdUnreachable so main() maps it to the same soft-skip
    (exit 3): the committed snapshot is kept.
    """


_HEX = set("0123456789abcdef")
# The short commit at the end of a snapshot version (1.2.0-260930-42a2ed4 or
# 1.2.0-260930-42a2ed4.envoy).
_SNAPSHOT_VERSION_COMMIT = re.compile(r"-([0-9a-f]{7,40})(?:\.envoy)?$")


def is_commit(text, short=False):
    if not isinstance(text, str) or not text or not set(text) <= _HEX:
        return False
    return 7 <= len(text) <= 40 if short else len(text) == 40


def osv_ref_for(meta, version):
    """The git ref (tag, or commit) cpe-map.yaml says the pin `version` is.

    `osv_ref` is a template: {version}, {version_us} (dots as underscores) and
    {snapshot_commit} (the short commit in a snapshot version such as
    1.2.0-260930-42a2ed4.envoy). Without `osv_ref` the pin itself must be a
    commit. Returns None when no ref can be formed.
    """
    template = meta.get("osv_ref")
    if not template:
        return version if is_commit(version) else None
    fields = {"version": version, "version_us": version.replace(".", "_")}
    if "{snapshot_commit}" in template:
        m = _SNAPSHOT_VERSION_COMMIT.search(version)
        if not m:
            return None
        fields["snapshot_commit"] = m.group(1)
    try:
        return template.format(**fields)
    except (KeyError, IndexError, ValueError):
        return None


def _http_json(url, body=None, timeout=60):
    data = json.dumps(body).encode() if body is not None else None
    headers = {"User-Agent": USER_AGENT,
               "Accept": "application/json"}
    if data is not None:
        headers["Content-Type"] = "application/json"
    token = os.environ.get("GITHUB_TOKEN") if url.startswith(GITHUB_API) else None
    if token:
        headers["Authorization"] = f"Bearer {token}"
    req = urllib.request.Request(url, data=data, headers=headers)
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.load(resp)


def resolve_commit(repo_url, ref):
    """Resolve `ref` (a tag, or a full or short commit) in `repo_url` -> sha.

    A full commit is checked to exist in `repo_url` (GitHub API for a
    github.com repo, else a one-commit `git fetch`), so a wrong repository
    fails instead of reading as "no records". A tag is looked up with
    `git ls-remote` (an annotated tag is peeled to its commit). A short
    commit is expanded through the GitHub API, so it needs a github.com repo.
    The GitHub API uses GITHUB_TOKEN when set. Raises OsvUnreachable when the
    remote cannot be read and OsvFeedError when the ref does not exist.
    """
    m = re.match(r"^https://github\.com/([\w.-]+/[\w.-]+?)(?:\.git)?/?$",
                 repo_url)
    if is_commit(ref):
        verify_commit(repo_url, ref, m.group(1) if m else None)
        return ref
    if is_commit(ref, short=True):
        if not m:
            raise OsvFeedError(f"short commit {ref} needs a github.com repo, "
                               f"not {repo_url}")
        try:
            sha = _http_json(
                f"{GITHUB_API}/repos/{m.group(1)}/commits/{ref}")["sha"]
        except (urllib.error.URLError, OSError, ValueError, KeyError) as exc:
            raise OsvUnreachable(f"GitHub API for {repo_url}@{ref}: {exc}")
        if not is_commit(sha) or not sha.startswith(ref):
            raise OsvFeedError(f"{repo_url}@{ref} resolved to {sha!r}")
        return sha
    try:
        out = subprocess.run(
            ["git", "ls-remote", "--tags", repo_url,
             f"refs/tags/{ref}", f"refs/tags/{ref}^{{}}"],
            capture_output=True, text=True, timeout=120, check=True).stdout
    except (subprocess.SubprocessError, OSError) as exc:
        raise OsvUnreachable(f"git ls-remote {repo_url}: {exc}")
    refs = {}
    for line in out.splitlines():
        sha, _, name = line.partition("\t")
        refs[name] = sha
    sha = refs.get(f"refs/tags/{ref}^{{}}") or refs.get(f"refs/tags/{ref}")
    if not is_commit(sha):
        raise OsvFeedError(f"tag {ref} not found in {repo_url}")
    return sha


def verify_commit(repo_url, sha, github_slug=None):
    """Raise OsvFeedError unless commit `sha` exists in `repo_url`."""
    if github_slug:
        try:
            got = _http_json(
                f"{GITHUB_API}/repos/{github_slug}/commits/{sha}").get("sha")
        except urllib.error.HTTPError as exc:
            if exc.code in (404, 422):
                raise OsvFeedError(f"commit {sha} not found in {repo_url}")
            raise OsvUnreachable(f"GitHub API for {repo_url}@{sha}: {exc}")
        except (urllib.error.URLError, OSError, ValueError) as exc:
            raise OsvUnreachable(f"GitHub API for {repo_url}@{sha}: {exc}")
        if got != sha:
            raise OsvFeedError(f"commit {sha} not found in {repo_url}")
        return
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        git = ["git", "-C", tmp]
        try:
            # Reachability first, so a failed fetch below means "no such
            # commit" (servers word that differently) and not an outage.
            subprocess.run(["git", "ls-remote", repo_url, "HEAD"], check=True,
                           capture_output=True, timeout=120)
        except (subprocess.SubprocessError, OSError) as exc:
            raise OsvUnreachable(f"git ls-remote {repo_url}: {exc}")
        try:
            subprocess.run(git + ["init", "-q", "--bare"], check=True,
                           capture_output=True, timeout=60)
            done = subprocess.run(
                git + ["fetch", "-q", "--depth=1", "--filter=blob:none",
                       repo_url, sha],
                capture_output=True, text=True, timeout=300)
        except (subprocess.SubprocessError, OSError) as exc:
            raise OsvUnreachable(f"git fetch {repo_url}: {exc}")
        if done.returncode != 0:
            err = (done.stderr or "").strip().splitlines()[-1:] or [""]
            raise OsvFeedError(f"commit {sha} not found in {repo_url} "
                               f"({err[0]})")


def _osv_transient(exc):
    """True for an error worth retrying: HTTP 429 or 5xx, a timeout, or a
    network error. Any other HTTP status (a 4xx) is final."""
    if isinstance(exc, urllib.error.HTTPError):
        return exc.code == 429 or 500 <= exc.code < 600
    # socket.timeout is TimeoutError from Python 3.10 on, not before.
    return isinstance(exc, (urllib.error.URLError, TimeoutError,
                            socket.timeout))


def _osv_query(body):
    """POST one OSV.dev query, retrying transient errors.

    After OSV_QUERY_ATTEMPTS the last error is raised unchanged, so the
    caller handles it exactly as it would a single failed attempt.
    """
    for attempt in range(OSV_QUERY_ATTEMPTS):
        try:
            return _http_json(OSV_QUERY_API, body)
        except (urllib.error.URLError, TimeoutError, socket.timeout) as exc:
            if not _osv_transient(exc) or attempt + 1 == OSV_QUERY_ATTEMPTS:
                raise
            delay = OSV_BACKOFF_BASE_SECONDS * (2 ** attempt)
            print(f"  OSV query error ({exc}): retry {attempt + 1}/"
                  f"{OSV_QUERY_ATTEMPTS - 1} in {delay:.0f}s", file=sys.stderr)
            time.sleep(delay)


def fetch_osv_commit(sha, refresh=False, offline=False):
    """All OSV.dev records that list commit `sha` as affected (raw), cached."""
    path = os.path.join(CACHE_DIR, f"osv-commit-{sha}.json")
    if not refresh and os.path.exists(path):
        with open(path) as f:
            return json.load(f)
    if offline:
        raise OsvFeedError(f"no cached OSV response for commit {sha} "
                           f"(--offline)")
    vulns, token = [], None
    while True:
        body = {"commit": sha}
        if token:
            body["page_token"] = token
        try:
            page = _osv_query(body)
        except (urllib.error.URLError, OSError, ValueError) as exc:
            raise OsvUnreachable(f"OSV query for commit {sha}: {exc}")
        vulns.extend(page.get("vulns", []))
        token = page.get("next_page_token")
        time.sleep(OSV_SLEEP_SECONDS)
        if not token:
            break
    os.makedirs(CACHE_DIR, exist_ok=True)
    with open(path, "w") as f:
        json.dump(vulns, f)
    return vulns


def _cvss3_roundup(x):
    i = int(round(x * 100000))
    return i / 100000.0 if i % 10000 == 0 else (i // 10000 + 1) / 10.0


_CVSS3_W = {
    "AV": {"N": 0.85, "A": 0.62, "L": 0.55, "P": 0.2},
    "AC": {"L": 0.77, "H": 0.44},
    "UI": {"N": 0.85, "R": 0.62},
    "CIA": {"H": 0.56, "L": 0.22, "N": 0.0},
}


def cvss3_base_score(vector):
    """CVSS v3.0/v3.1 base score of a vector string, or None if unreadable."""
    if not isinstance(vector, str) or not vector.startswith("CVSS:3"):
        return None
    try:
        m = dict(part.split(":", 1) for part in vector.split("/")[1:])
        changed = m["S"] == "C"
        pr = {"N": 0.85, "L": 0.68 if changed else 0.62,
              "H": 0.5 if changed else 0.27}[m["PR"]]
        w = _CVSS3_W["CIA"]
        iss = 1 - (1 - w[m["C"]]) * (1 - w[m["I"]]) * (1 - w[m["A"]])
        impact = (7.52 * (iss - 0.029) - 3.25 * (iss - 0.02) ** 15
                  if changed else 6.42 * iss)
        expl = (8.22 * _CVSS3_W["AV"][m["AV"]] * _CVSS3_W["AC"][m["AC"]] * pr
                * _CVSS3_W["UI"][m["UI"]])
    except (KeyError, ValueError):
        return None
    if impact <= 0:
        return 0.0
    total = 1.08 * (impact + expl) if changed else impact + expl
    return _cvss3_roundup(min(total, 10))


def severity_name(score):
    if score >= 9.0:
        return "CRITICAL"
    if score >= 7.0:
        return "HIGH"
    if score >= 4.0:
        return "MEDIUM"
    return "LOW" if score > 0 else "NONE"


# The score a severity label stands for: the lower bound of its CVSS band.
OSV_LABEL_SCORE = {"CRITICAL": 9.0, "HIGH": 7.0, "MODERATE": 4.0,
                   "MEDIUM": 4.0, "LOW": 0.1}
OSV_FALLBACK_SCORE = 7.0


def minimize_osv_record(v):
    """Prune a raw OSV record to what the matcher reads."""
    out = {"id": v.get("id", ""), "published": v.get("published", "")}
    aliases = sorted(a for a in v.get("aliases") or [] if isinstance(a, str))
    if aliases:
        out["aliases"] = aliases
    if v.get("withdrawn"):
        out["withdrawn"] = v["withdrawn"]
    summary = (v.get("summary") or v.get("details") or "").strip()
    if summary:
        out["summary"] = summary.splitlines()[0][:240]
    places = [v] + [a for a in v.get("affected") or [] if isinstance(a, dict)]
    for place in places:
        for sev in place.get("severity") or []:
            if sev.get("type") == "CVSS_V3" and sev.get("score"):
                out["cvss_v3"] = sev["score"]
                break
        if "cvss_v3" in out:
            break
    for place in places:
        for key in ("database_specific", "ecosystem_specific"):
            label = (place.get(key) or {}).get("severity")
            if isinstance(label, str) and label.upper() in OSV_LABEL_SCORE:
                out["severity_label"] = label.upper()
                break
        if "severity_label" in out:
            break
    return out


def osv_record_severity(rec):
    """-> (score, severity name, basis); basis is cvss_v3, label or fallback."""
    score = cvss3_base_score(rec.get("cvss_v3"))
    if score is not None:
        return score, severity_name(score), "cvss_v3"
    label = rec.get("severity_label")
    if label in OSV_LABEL_SCORE:
        return OSV_LABEL_SCORE[label], label, "label"
    return OSV_FALLBACK_SCORE, "HIGH", "fallback"


def osv_ignore_applies(entry, version):
    """An osv-ignore.yaml entry holds only at its exact pinned_version."""
    return entry.get("pinned_version") == version


def evaluate_osv(name, version, records, nvd_ids, floor, ignores, osv_ignores,
                 feed_index=None, feed_url=None):
    """Filter one dep's OSV records for its pinned commit. Pure: no I/O.

    Order: withdrawn -> already reported or retired by the NVD path for this
    dep (`nvd_ids`, by id or alias)
    -> severity floor -> upstream feed (by CVE alias) -> cve-ignore.yaml (by
    CVE alias) -> osv-ignore.yaml (by id or alias, exact pin).
    Returns a dict of findings, fixed_in_pin, cve_ignores_used,
    osv_ignores_used, osv_ignores_inapplicable, deduped and fallback (ids of
    the records at/above the floor only through the fallback severity).
    """
    out = {"findings": [], "fixed_in_pin": [], "cve_ignores_used": [],
           "osv_ignores_used": [], "osv_ignores_inapplicable": [],
           "deduped": [], "fallback": [], "fixed_in_overrides": []}
    for rec in records:
        oid = rec.get("id", "")
        if rec.get("withdrawn"):
            continue
        names = [oid] + list(rec.get("aliases", []))
        if any(n in nvd_ids for n in names):
            out["deduped"].append(oid)
            continue
        score, sev, basis = osv_record_severity(rec)
        if score < floor:
            continue
        if basis == "fallback":
            out["fallback"].append(oid)
        cves = [n for n in names if n.startswith("CVE-")]
        row = {"cve": oid, "aliases": rec.get("aliases", []), "score": score,
               "severity": sev, "severity_basis": basis,
               "published": rec.get("published", ""),
               "description": rec.get("summary", ""), "source": "OSV"}
        if feed_index is not None:
            fix = next((f for f in (osv_fixed_in_pin(feed_index.get(c), version)
                                    for c in cves) if f is not None), None)
            if fix is not None:
                out["fixed_in_pin"].append(dict(row, fixed=fix, feed=feed_url))
                continue
        hit = next((c for c in cves if (c, name) in ignores
                    and ignore_applies(ignores[(c, name)], version)), None)
        if hit:
            out["cve_ignores_used"].append(hit)
            if ignores[(hit, name)].get("fixed_in"):
                # The entry says the pin carries the fix, but OSV lists the
                # pinned commit as affected: worth a second look.
                out["fixed_in_overrides"].append(hit)
            continue
        key = next((n for n in names if (n, name) in osv_ignores), None)
        if key is not None:
            if osv_ignore_applies(osv_ignores[(key, name)], version):
                out["osv_ignores_used"].append(key)
                continue
            out["osv_ignores_inapplicable"].append(key)
        out["findings"].append(row)
    for k in out:
        if k in ("findings", "fixed_in_pin"):
            out[k].sort(key=lambda f: (-(f["score"] or 0), f["cve"]))
        else:
            out[k] = sorted(set(out[k]))
    return out


def minimize_vuln(v, cpe=None):
    """Prune a raw NVD `vulnerabilities[]` entry to the fields the matcher reads.

    Keeps the nested `{"cve": {...}}` shape and only the FIRST CVSS metric of the
    highest-priority family (matching cve_severity's preference order), so the
    extraction helpers need no snapshot-specific code path. With `cpe` (the
    `cpe:2.3:a:vendor:product` the record was fetched for), it also keeps the
    record's vulnerable configuration entries for that product, compacted to
    `nvd_affected`: an exact version as a string, a range as a dict of its
    bounds (plus `version` when NVD gives both, and `negate` for an entry in
    a negated node), which nvd_range_verdict() reads.
    """
    cve = v.get("cve", {})
    out_cve = {
        "id": cve.get("id", ""),
        "published": cve.get("published", ""),
    }
    # vulnStatus only matters when it's "Rejected" (scan() skips those). Keep
    # ONLY that value — NVD flips Analyzed<->Modified routinely without any
    # material change, and retaining it would churn the committed snapshot daily.
    if cve.get("vulnStatus") == "Rejected":
        out_cve["vulnStatus"] = "Rejected"
    # English description, trimmed the same way cve_description reads it.
    desc = cve_description(cve)
    if desc:
        out_cve["descriptions"] = [{"lang": "en", "value": desc}]
    # Single representative CVSS metric, in cve_severity's preference order.
    metrics = cve.get("metrics", {})
    for key in ("cvssMetricV31", "cvssMetricV30", "cvssMetricV40", "cvssMetricV2"):
        arr = metrics.get(key)
        if arr:
            d = arr[0].get("cvssData", {})
            entry = {"cvssData": {
                "baseScore": d.get("baseScore"),
                "baseSeverity": d.get("baseSeverity",
                                      arr[0].get("baseSeverity", "")),
            }}
            # cvssMetricV2 carries baseSeverity as a sibling of cvssData.
            if key == "cvssMetricV2" and arr[0].get("baseSeverity"):
                entry["baseSeverity"] = arr[0].get("baseSeverity")
            out_cve["metrics"] = {key: [entry]}
            break
    if cpe:
        affected = {}
        for m in _product_matches(cve, cpe):
            fields = m["criteria"].split(":")
            version = fields[5] if len(fields) > 5 else ""
            bounds = {k: m[k] for k in NVD_BOUND_KEYS if m.get(k)}
            if bounds and version != "*":
                bounds["version"] = version
            if m.get("negate"):
                bounds = dict(bounds, version=version, negate=True)
            item = bounds or version
            affected[json.dumps(item, sort_keys=True)] = item
        if affected:
            out_cve["nvd_affected"] = [affected[k] for k in sorted(affected)]
    return {"cve": out_cve}


# NVD configuration bounds, in the names of the NVD 2.0 `cpeMatch` objects.
NVD_BOUND_KEYS = ("versionStartIncluding", "versionStartExcluding",
                  "versionEndIncluding", "versionEndExcluding")


def _product_matches(cve, cpe):
    """The record's vulnerable `cpeMatch` entries naming `cpe`'s
    vendor:product (part, vendor and product equal; any version). A
    minimized record's `nvd_affected` list is expanded back to that shape."""
    want = cpe.split(":")[:5]
    if "nvd_affected" in cve:
        out = []
        for item in cve.get("nvd_affected") or []:
            if isinstance(item, dict):
                bounds = {k: item[k] for k in NVD_BOUND_KEYS if item.get(k)}
                if item.get("negate"):
                    bounds["negate"] = True
                version = item.get("version", "*")
            else:
                bounds, version = {}, item
            out.append(dict(bounds, criteria=":".join(
                want + [str(version)] + ["*"] * 7)))
        return out
    out = []
    for conf in cve.get("configurations") or []:
        for node in conf.get("nodes") or []:
            negate = bool(conf.get("negate") or node.get("negate"))
            for m in node.get("cpeMatch") or []:
                crit = str(m.get("criteria", ""))
                if m.get("vulnerable", True) and crit.split(":")[:5] == want:
                    out.append(dict(m, negate=True) if negate else m)
    return out


def _outside(pin, bounds):
    """Whether `pin` falls outside a range; values are mutually comparable."""
    return (("versionStartIncluding" in bounds and pin < bounds["versionStartIncluding"])
            or ("versionStartExcluding" in bounds and pin <= bounds["versionStartExcluding"])
            or ("versionEndIncluding" in bounds and pin > bounds["versionEndIncluding"])
            or ("versionEndExcluding" in bounds and pin >= bounds["versionEndExcluding"]))


def _describe_bounds(bounds):
    ops = (("versionStartIncluding", ">="), ("versionStartExcluding", ">"),
           ("versionEndIncluding", "<="), ("versionEndExcluding", "<"))
    return " ".join(f"{op} {bounds[k]}" for k, op in ops if k in bounds)


_ISO_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


def nvd_range_verdict(cve, cpe, version, release_date=None):
    """Whether NVD's own configurations put the pinned `version` of `cpe` in
    the affected range of this record. Returns (verdict, note):

      ("affected", None)   an entry includes the pin;
      ("outside", bounds)  no entry includes the pin and at least one version
                           RANGE excludes it; `bounds` names the ranges;
      ("unknown", why)     the record cannot exclude the pin: the record
                           counts as affected, with `why`;
      (None, None)         the record names no configuration for this CPE (an
                           older snapshot, or NVD has not analysed it): the
                           publish-date filter alone decides, as before.

    An entry is an exact version (criteria version, no bounds), any version
    (`*`, no bounds), or a range (versionStart/End Including/Excluding).
    Versions compare as dotted numerics (parse_version: 2.1.5.1 < 2.1.90,
    1.2 == 1.2.0); anything else is not comparable. Only a range can exclude
    the pin: NVD often lists just the versions someone reported (one exact
    version for a bug that spans many releases), so a record whose entries
    are all exact versions other than the pin is "unknown", not "outside".
    An entry in a negated node, an entry with both a version and bounds, and
    a version or bound that does not parse are "unknown" too.

    A range whose bounds are all dates (YYYY-MM-DD: NVD's form for a project
    without release numbers, such as the 2021 libaom records) is decided by
    the dep's `release_date` (cpe-map.yaml), compared as a date with the same
    inclusive/exclusive rules; without a release_date it is "unknown". Such a
    range is decided this way even when the pin itself is a commit.
    """
    matches = _product_matches(cve, cpe)
    if not matches:
        return None, None
    pin = parse_version(version)
    # A short commit hash can be all digits; a real version that long has
    # dots (dates are written 20260107.1 or 2025-11-05).
    pin_note = None
    if pin is None or (str(version).isdigit() and len(str(version)) >= 7):
        pin = None
        pin_note = (f"pinned version {version!r} is not comparable with "
                    f"NVD's ranges")
    release = release_date if isinstance(release_date, str) \
        and _ISO_DATE.match(release_date) else None
    unknown, exact_other, excluded = None, [], []
    for m in matches:
        fields = m["criteria"].split(":")
        exact = fields[5] if len(fields) > 5 else ""
        bounds = {k: m[k] for k in NVD_BOUND_KEYS if m.get(k)}
        if m.get("negate"):
            unknown = "NVD lists the CPE in a negated configuration node"
            continue
        if bounds and exact == "*" and all(
                isinstance(v, str) and _ISO_DATE.match(v)
                for v in bounds.values()):
            if release is None:
                unknown = (f"NVD range {bounds} is a date range and the dep "
                           f"has no release_date")
                continue
            if _outside(release, bounds):
                excluded.append(f"{_describe_bounds(bounds)} (date bound vs "
                                f"release_date {release})")
                continue
            return "affected", None
        if pin is None:
            unknown = pin_note
            continue
        if not bounds:
            if exact == "*":
                return "affected", None
            ev = parse_version(exact)
            if ev is None:
                unknown = f"NVD version {exact!r} is not comparable"
            elif ev == pin:
                return "affected", None
            else:
                exact_other.append(exact)
            continue
        if exact != "*":
            unknown = f"NVD entry {m['criteria']} has both a version and bounds"
            continue
        parsed = {k: parse_version(v) for k, v in bounds.items()}
        if any(v is None for v in parsed.values()):
            unknown = f"NVD range {bounds} is not comparable"
            continue
        if _outside(pin, parsed):
            excluded.append(_describe_bounds(bounds))
            continue
        return "affected", None
    if unknown:
        return "unknown", unknown
    if not excluded:
        shown = ", ".join(sorted(set(exact_other))[:5])
        more = "" if len(set(exact_other)) <= 5 else ", ..."
        return "unknown", (f"NVD lists only exact versions ({shown}{more}); "
                           f"not used to exclude")
    return "outside", "; ".join(sorted(set(excluded)))


_VERDICT_RANK = {"affected": 0, "unknown": 1, None: 2, "outside": 3}


def combined_range_verdict(copies, version, release_date=None):
    """nvd_range_verdict over every (cpe, record) copy of one CVE: a record
    NVD files under several of a dep's CPE names is read under each name.
    It is "outside" only when every copy is; otherwise the most cautious
    verdict wins (affected, then unknown, then no configuration)."""
    verdicts = [(nvd_range_verdict(rec, cpe, version, release_date), cpe)
                for cpe, rec in copies]
    if not verdicts:
        return None, None
    (best, note), _ = min(verdicts, key=lambda v: _VERDICT_RANK[v[0][0]])
    if best == "outside" and len(verdicts) > 1:
        note = "; ".join(f"{cpe}: {n}" for (_, n), cpe in verdicts)
    return best, note


def osv_feed_affects(entries, pinned):
    """Whether the dep's own OSV feed lists `pinned` as affected by a CVE:
    True when some range marks it affected, False when every range was
    evaluated and none does, None when a version cannot be ordered (the
    same range walk as osv_fixed_in_pin)."""
    pv = parse_version(pinned)
    if pv is None or not entries:
        return None
    evaluated = False
    for e in entries:
        for rng in e.get("ranges", []):
            walked = []
            for ev in rng.get("events", []):
                (kind, raw), = ev.items()
                ver = parse_version(raw)
                if ver is None:
                    return None
                walked.append((ver, kind))
            if not walked:
                continue
            evaluated = True
            walked.sort(key=lambda w: w[0])
            affected = False
            for ver, kind in walked:
                if kind == "introduced" and pv >= ver:
                    affected = True
                elif kind == "fixed" and pv >= ver:
                    affected = False
                elif kind == "last_affected" and pv > ver:
                    affected = False
            if affected:
                return True
    return False if evaluated else None


def build_snapshot(cpe_to_vulns, path=SNAPSHOT_PATH, allow_shrink=False,
                   feeds=None, osv=None):
    """Write the deterministic compact snapshot from {cpe: [raw vulns]}.

    `feeds` is {feed_url: minimized entries, or None if this run could not
    fetch it}. A feed that failed is CARRIED FORWARD from the existing snapshot
    (an older copy of an upstream feed can only list fewer fixes, so it never
    retires more findings than a fresh one would); a feed never fetched
    successfully is simply absent, and the scan falls back to NVD-only for it.

    `osv` is {"pins": {dep: {pin, ref, repo, commit}}, "commits": {sha: [raw
    OSV records]}} from the scan's OSV pass, stored as `osv_pins` and
    `osv_commits` (records minimized, keyed by commit).

    No-shrink guard: refuse to overwrite an existing snapshot with one covering
    FEWER CPEs unless allow_shrink=True. A live rebuild that lost CPEs to NVD
    rate-limiting (or a removed dep) must not silently replace a complete mirror
    with a degraded one — that is exactly how the committed snapshot decayed
    19->4->0 CPEs and blinded the gate. A legitimate CPE removal passes
    --allow-snapshot-shrink explicitly.
    """
    new_cpes = set(cpe_to_vulns)
    old_feeds = {}
    if os.path.exists(path):
        try:
            _, old_feeds = load_snapshot_doc(path)
        except Exception:  # noqa: BLE001  (unreadable/old-schema -> no carry)
            old_feeds = {}
    if not allow_shrink and os.path.exists(path):
        try:
            old_cpes = set(load_snapshot(path))
        except Exception:  # noqa: BLE001  (unreadable/old-schema -> no guard)
            old_cpes = set()
        missing = old_cpes - new_cpes
        if missing:
            raise RuntimeError(
                f"refusing to shrink snapshot {path}: {len(new_cpes)} CPEs "
                f"would replace {len(old_cpes)} — dropping {sorted(missing)}. "
                f"Likely an NVD fetch failure (a CPE silently lost). Re-run, or "
                f"pass --allow-snapshot-shrink if the CPE was intentionally "
                f"removed.")
    snap = {
        "schema": SNAPSHOT_SCHEMA,
        "generated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "source": NVD_API,
        "cpes": {},
    }
    for cpe in sorted(cpe_to_vulns):
        minimized = [minimize_vuln(v, cpe) for v in cpe_to_vulns[cpe]]
        minimized.sort(key=lambda m: m["cve"].get("id", ""))
        snap["cpes"][cpe] = minimized
    out_feeds = {}
    for url, entries in sorted((feeds or {}).items()):
        if entries is None:
            if url in old_feeds:
                print(f"  WARNING: OSV feed {url} not refreshed this run — "
                      f"carrying the previous snapshot copy forward",
                      file=sys.stderr)
                out_feeds[url] = old_feeds[url]
            continue
        out_feeds[url] = entries
    if out_feeds:
        snap["osv_feeds"] = out_feeds
    if osv and osv.get("pins"):
        snap["osv_pins"] = {d: osv["pins"][d] for d in sorted(osv["pins"])}
        snap["osv_commits"] = {
            sha: sorted((minimize_osv_record(r) for r in recs),
                        key=lambda r: r["id"])
            for sha, recs in sorted(osv.get("commits", {}).items())}
    os.makedirs(os.path.dirname(path) or ".", exist_ok=True)
    with open(path, "w") as f:
        json.dump(snap, f, indent=1, sort_keys=True)
        f.write("\n")
    return snap


def load_snapshot_doc(path=SNAPSHOT_PATH):
    """Load the committed snapshot -> ({cpe: [vulns]}, {feed_url: entries}).

    The feeds map is empty for a schema-1 snapshot (or one whose daily refresh
    never captured a feed); the scan then falls back to NVD-only per dep.
    """
    with open(path) as f:
        snap = json.load(f)
    schema = snap.get("schema")
    if schema not in SNAPSHOT_SCHEMAS_READABLE:
        raise RuntimeError(
            f"snapshot {path} schema {schema} not in "
            f"{SNAPSHOT_SCHEMAS_READABLE}; rebuild with --refresh "
            f"--build-snapshot")
    feeds = snap.get("osv_feeds", {})
    if not isinstance(feeds, dict):
        feeds = {}
    return snap.get("cpes", {}), feeds


def snapshot_age(generated, now=None):
    """Age in days (float) of a snapshot `generated` stamp, or None.

    None means the stamp is missing or not an ISO-8601 UTC time; the caller
    treats that as too old (fail closed).
    """
    if not isinstance(generated, str):
        return None
    try:
        when = datetime.strptime(generated, "%Y-%m-%dT%H:%M:%SZ")
    except ValueError:
        return None
    when = when.replace(tzinfo=timezone.utc)
    now = now or datetime.now(timezone.utc)
    return (now - when).total_seconds() / 86400.0


def check_snapshot_age(generated, path=SNAPSHOT_PATH, now=None,
                       warn_days=SNAPSHOT_WARN_AGE_DAYS,
                       max_days=SNAPSHOT_MAX_AGE_DAYS):
    """Classify the snapshot age -> (status, message).

    status is "ok", "warn" (older than warn_days) or "expired" (older than
    max_days, no readable `generated` stamp, or a stamp more than
    SNAPSHOT_FUTURE_SKEW_DAYS in the future). message is empty for "ok".
    """
    age = snapshot_age(generated, now=now)
    refresh = (
        "To refresh: merge the open 'Refresh the NVD snapshot' pull request "
        "(branch bot/nvd-snapshot-refresh; when the workflow token may not "
        "open it, an open 'NVD snapshot refresh ready' issue links to it), or "
        "run the 'NVD snapshot refresh' workflow if neither exists. Fallback "
        "by hand: python3 tools/dependency/cve_scan.py --refresh "
        "--build-snapshot tools/dependency/nvd-snapshot.json, then open a "
        "pull request with the updated file.")
    if age is None:
        return "expired", (
            f"snapshot {path} has no readable 'generated' stamp "
            f"({generated!r}); its age is unknown, so it cannot be trusted. "
            f"{refresh}")
    if age < -SNAPSHOT_FUTURE_SKEW_DAYS:
        return "expired", (
            f"snapshot {path} has a 'generated' stamp {generated} more than "
            f"{SNAPSHOT_FUTURE_SKEW_DAYS} day(s) in the future; its age is "
            f"unknown, so it cannot be trusted. {refresh}")
    if age > max_days:
        return "expired", (
            f"snapshot {path} was generated {generated}, {int(age)} days ago, "
            f"past the maximum age of {max_days} days. A mirror this old "
            f"misses every CVE published since, so the scan refuses to run. "
            f"{refresh}")
    if age > warn_days:
        return "warn", (
            f"snapshot {path} was generated {generated}, {int(age)} days ago "
            f"(warning age {warn_days} days; the scan fails after {max_days}). "
            f"CVEs published since then are not covered. {refresh}")
    return "ok", ""


def load_snapshot(path=SNAPSHOT_PATH):
    """Load the committed snapshot -> {cpe: [vulns]} (matcher-shaped)."""
    return load_snapshot_doc(path)[0]


def load_snapshot_osv(path=SNAPSHOT_PATH):
    """-> {"pins": {dep: {...}}, "commits": {sha: [minimized records]}}.

    Both maps are empty for a snapshot from before the OSV source (schema 1
    and 2); a dep with an `osv_git` then fails closed in the scan.
    """
    with open(path) as f:
        snap = json.load(f)
    pins = snap.get("osv_pins")
    commits = snap.get("osv_commits")
    return {"pins": pins if isinstance(pins, dict) else {},
            "commits": commits if isinstance(commits, dict) else {}}


# ---------------------------------------------------------------------------
# CVE field extraction
# ---------------------------------------------------------------------------
def cve_severity(cve):
    """Best available CVSS base score: prefer v3.1/v3.0, fall back to v2."""
    metrics = cve.get("metrics", {})
    for key in ("cvssMetricV31", "cvssMetricV30", "cvssMetricV40"):
        arr = metrics.get(key)
        if arr:
            d = arr[0].get("cvssData", {})
            return d.get("baseScore"), d.get("baseSeverity", "")
    arr = metrics.get("cvssMetricV2")
    if arr:
        return arr[0].get("cvssData", {}).get("baseScore"), \
            arr[0].get("baseSeverity", "")
    return None, ""


def cve_published(cve):
    # NVD `published` is e.g. "2024-09-11T12:00:00.000" (naive, UTC-implied).
    pub = cve.get("published", "")
    try:
        dt = datetime.fromisoformat(pub.replace("Z", "+00:00"))
    except ValueError:
        return None
    if dt.tzinfo is None:
        dt = dt.replace(tzinfo=timezone.utc)
    return dt


def cve_description(cve):
    for d in cve.get("descriptions", []):
        if d.get("lang") == "en":
            return d.get("value", "").strip().replace("\n", " ")
    return ""


# ---------------------------------------------------------------------------
# Scan
# ---------------------------------------------------------------------------
def ignore_applies(entry, version):
    """Whether an ignore entry is in force for the pinned `version`.

    An entry without `fixed_in` or `pinned_version` always applies. With
    `pinned_version`, it applies only while the pinned version is exactly that
    string (for a pin that is no release, such as a snapshot of upstream
    master, so a moved pin is re-triaged). With `fixed_in`, it applies only
    while the pinned version is >= fixed_in; an unparseable fixed_in or pin
    cannot be ordered, so the entry does NOT apply (the finding stands and
    validate-deps.py reports the entry as inconsistent).
    """
    pinned = entry.get("pinned_version")
    if pinned and pinned != version:
        return False
    fixed_in = entry.get("fixed_in")
    if not fixed_in:
        return True
    fv, pv = parse_version(fixed_in), parse_version(version)
    return fv is not None and pv is not None and pv >= fv


def evaluate_dep(name, version, rel_dt, vulns, floor, ignores, feed_index=None,
                 feed_url=None, cpe=None, outside=None, copies_of=None,
                 release_date=None):
    """Filter one dep's candidate CVEs. Pure: no I/O.

    Order: Rejected -> severity floor -> publish-date filter -> upstream OSV
    feed ("fixed in pin", only when `feed_index` is not None) -> ignore list
    -> NVD's affected range (only with `cpe`): a record whose configurations
    exclude the pin is appended to `outside` (when given, with the excluding
    bounds in `nvd_excluded_by`) instead of being a finding, unless the dep's
    upstream feed lists the pin as affected or cannot be ordered; a record
    the range check cannot use stays a finding with a `range_note`, and one
    without configurations is decided by the date alone. `copies_of` maps a
    CVE id to every (CPE name, record) it was found under (a dep with
    cpe_aliases); the range check reads each copy and the record is outside
    only when every copy is (combined_range_verdict). Without it the record
    is read under `cpe`.
    `release_date` (YYYY-MM-DD) decides a range NVD bounds with dates.
    Returns (findings, fixed_in_pin, ignores_used, ignores_inapplicable).
    """
    findings, fixed, used, inapplicable = [], [], [], []
    for v in vulns:
        cve = v.get("cve", {})
        cid = cve.get("id", "")
        if cve.get("vulnStatus") == "Rejected":
            continue
        score, sev = cve_severity(cve)
        if score is None or score < floor:
            continue
        pub = cve_published(cve)
        if rel_dt and pub and pub < rel_dt:
            continue  # pre-release-date: pinned version postdates the CVE
        row = {
            "cve": cid,
            "score": score,
            "severity": sev,
            "published": cve.get("published", ""),
            "description": cve_description(cve)[:240],
        }
        if feed_index is not None:
            fix = osv_fixed_in_pin(feed_index.get(cid), version)
            if fix is not None:
                fixed.append(dict(row, fixed=fix, feed=feed_url))
                continue
        entry = ignores.get((cid, name))
        if entry is not None:
            if ignore_applies(entry, version):
                used.append(cid)
                continue
            inapplicable.append(cid)
        copies = (copies_of or {}).get(cid) or ([(cpe, cve)] if cpe else [])
        if copies:
            verdict, note = combined_range_verdict(copies, version,
                                                   release_date)
            if verdict == "outside" and feed_index is not None \
                    and cid in feed_index:
                upstream = osv_feed_affects(feed_index[cid], version)
                if upstream is not False:
                    verdict = "unknown"
                    note = (f"NVD's ranges exclude the pin ({note}), but the "
                            f"upstream feed "
                            + ("lists it as affected" if upstream
                               else "cannot be ordered against it"))
            if verdict == "outside":
                if outside is not None:
                    outside.append(dict(row, nvd_excluded_by=note))
                continue
            if verdict == "unknown":
                row["range_note"] = note
        findings.append(row)
    if outside is not None:
        outside.sort(key=lambda f: (-(f["score"] or 0), f["cve"]))
    findings.sort(key=lambda f: (-(f["score"] or 0), f["cve"]))
    fixed.sort(key=lambda f: (-(f["score"] or 0), f["cve"]))
    return findings, fixed, sorted(used), sorted(inapplicable)


def scan(deps_subset=None, severity="medium", refresh=False, offline=False,
         snapshot=None, collect=None, snapshot_feeds=None, collect_feeds=None,
         snapshot_osv=None, collect_osv=None):
    """Match every annotated dep against NVD data and date/severity-filter.

    Data source per CPE:
      * snapshot is not None  -> read snapshot[cpe] (the committed mirror; offline)
      * else                  -> fetch_nvd(cpe, refresh, offline)
    Upstream OSV feed per dep (cpe-map.yaml `osv_feed`):
      * snapshot is not None  -> snapshot_feeds[url] (absent -> fallback)
      * else                  -> fetch_osv_feed(url, refresh, offline)
    A feed that is absent, unreachable or malformed never fails the scan and
    never passes it silently: that dep falls back to NVD findings + ignore list
    and the result carries `osv_feed_status` explaining why.
    If `collect` is a dict, the raw vulns fetched per CPE are stashed into it
    (collect[cpe] = vulns) so the caller can build a fresh snapshot in one pass;
    `collect_feeds` likewise gets {url: minimized entries, or None on failure}.
    OSV by commit per dep (cpe-map.yaml `osv_git`):
      * snapshot is not None  -> snapshot_osv (load_snapshot_osv). FAIL CLOSED:
        a pin the snapshot has no entry for (a bump without a rebuilt
        snapshot) or no records for is an evaluation error, not a pass.
      * else                  -> resolve the pin to a commit and query OSV.dev;
        `collect_osv` (if a dict) gets {"pins": ..., "commits": ...}.
    """
    cpe_map = load_cpe_map()
    ignores = load_ignores()
    osv_ignores = load_osv_ignores()
    floor = SEVERITY_FLOOR[severity]
    if snapshot is not None and snapshot_osv is None:
        snapshot_osv = {"pins": {}, "commits": {}}
    if collect_osv is not None:
        collect_osv.setdefault("pins", {})
        collect_osv.setdefault("commits", {})
    versions = dict(load_cpp_deps())
    if snapshot is not None and snapshot_feeds is None:
        snapshot_feeds = {}

    results = []
    for name, version in load_cpp_deps():
        if deps_subset and name not in deps_subset:
            continue
        meta = cpe_map.get(name)
        if meta is None:
            # completeness gate would have caught this; be loud anyway.
            results.append({"dep": name, "version": version, "cpe": None,
                            "error": "no cpe-map.yaml entry", "findings": []})
            continue
        cpe = meta.get("cpe", "")
        names = cpe_names(meta)
        rel = meta.get("release_date", "")
        osv_git = meta.get("osv_git") or None
        if cpe == "N/A" and not osv_git:
            results.append({"dep": name, "version": version, "cpe": "N/A",
                            "release_date": rel, "skipped": "N/A",
                            "justification": meta.get("justification", ""),
                            "findings": []})
            continue

        try:
            rel_dt = datetime.fromisoformat(rel + "T00:00:00+00:00")
        except ValueError:
            rel_dt = None

        try:
            # Each CPE name is queried (or read from the snapshot) on its own;
            # a record NVD files under more than one of them counts once, and
            # its range is checked under every name it was found under.
            vulns, copies_of = [], {}
            for cname in names:
                if snapshot is not None:
                    if cname not in snapshot:
                        raise RuntimeError(
                            f"CPE {cname} not in snapshot — rebuild with "
                            f"--refresh --build-snapshot")
                    got = snapshot[cname]
                else:
                    got = fetch_nvd(cname, refresh=refresh, offline=offline)
                    if collect is not None:
                        collect[cname] = got
                for v in got:
                    cid = v.get("cve", {}).get("id", "")
                    if cid:
                        seen = cid in copies_of
                        copies_of.setdefault(cid, []).append(
                            (cname, v.get("cve", {})))
                        if seen:
                            continue
                    vulns.append(v)
        except NvdUnreachable:
            # Upstream outage (rate-limit/503/network): abandon the live refresh
            # immediately rather than burning the full backoff budget on every
            # remaining CPE and then silently shrinking the snapshot. main()
            # maps this to a soft-skip (exit 3); the committed snapshot is kept.
            raise
        except Exception as exc:  # noqa: BLE001  (report-only: never crash)
            results.append({"dep": name, "version": version, "cpe": cpe,
                            "release_date": rel, "error": str(exc),
                            "findings": []})
            continue

        feed_url = meta.get("osv_feed") or None
        feed_index = None
        feed_status = None
        if feed_url:
            entries = None
            try:
                if snapshot is not None:
                    entries = snapshot_feeds.get(feed_url)
                    if entries is None:
                        raise OsvFeedError("feed not in snapshot")
                else:
                    entries = fetch_osv_feed(feed_url, refresh=refresh,
                                             offline=offline)
                feed_index = osv_index(entries)
                feed_status = "ok"
            except OsvFeedError as exc:
                entries = None
                feed_status = f"unavailable ({exc}); NVD-only fallback"
            if collect_feeds is not None and snapshot is None:
                collect_feeds[feed_url] = entries

        outside = []
        findings, fixed, used, inapplicable = evaluate_dep(
            name, version, rel_dt, vulns, floor, ignores, feed_index, feed_url,
            cpe=cpe if cpe != "N/A" else None, outside=outside,
            copies_of=copies_of,
            release_date=rel)
        res = {
            "dep": name, "version": version, "cpe": cpe,
            "release_date": rel, "candidate_cves": len(vulns),
            "findings": findings,
            "fixed_in_pin": fixed,
            "ignores_used": used,
        }
        if len(names) > 1:
            res["cpe_aliases"] = names[1:]
        if outside:
            res["outside_nvd_range"] = outside
        if inapplicable:
            res["ignores_inapplicable"] = inapplicable
        if feed_url:
            res["osv_feed"] = feed_url
            res["osv_feed_status"] = feed_status

        if osv_git:
            try:
                records, pin = _osv_records(
                    name, version, meta, snapshot is not None, snapshot_osv,
                    collect_osv, refresh, offline)
            except NvdUnreachable:
                raise
            except Exception as exc:  # noqa: BLE001  (fail closed: an error)
                res["error"] = f"OSV: {exc}"
                results.append(res)
                continue
            # Dedupe only against what the NVD path reported or retired: a
            # finding, a fixed-in-pin row, or an applied cve-ignore entry. A
            # CVE NVD lists but dropped (rejected, unscored, below the floor,
            # published before release_date) is not covered by NVD, so the
            # OSV record for the pinned commit must still be evaluated.
            nvd_ids = ({f["cve"] for f in findings} | {f["cve"] for f in fixed}
                       | set(used))
            o = evaluate_osv(name, version, records, nvd_ids, floor, ignores,
                             osv_ignores, feed_index, feed_url)
            res["findings"] = sorted(
                findings + o["findings"],
                key=lambda f: (-(f["score"] or 0), f["cve"]))
            res["fixed_in_pin"] = fixed + o["fixed_in_pin"]
            res["ignores_used"] = sorted(set(used + o["cve_ignores_used"]))
            res["osv_commit"] = pin["commit"]
            res["osv_records"] = len(records)
            res["osv_ignores_used"] = o["osv_ignores_used"]
            if o["osv_ignores_inapplicable"]:
                res["osv_ignores_inapplicable"] = o["osv_ignores_inapplicable"]
            res["osv_deduped"] = o["deduped"]
            res["severity_fallback"] = o["fallback"]
            if o["fixed_in_overrides"]:
                res["osv_fixed_in_overrides"] = o["fixed_in_overrides"]
        results.append(res)
    return results, versions


def _osv_records(name, version, meta, from_snapshot, snapshot_osv,
                 collect_osv, refresh, offline):
    """-> (OSV records for the pinned commit, pin entry). Raises on failure."""
    repo = meta["osv_git"]
    ref = osv_ref_for(meta, version)
    if from_snapshot:
        pin = snapshot_osv["pins"].get(name)
        if not pin or pin.get("pin") != version or pin.get("repo") != repo \
                or pin.get("ref") != ref:
            have = pin.get("pin") if pin else None
            raise RuntimeError(
                f"the snapshot has no OSV entry for {name} {version} (it has "
                f"{have!r}): the pin or its osv_git/osv_ref changed without a "
                f"snapshot rebuild. Rebuild with --refresh --build-snapshot")
        records = snapshot_osv["commits"].get(pin.get("commit"))
        if records is None:
            raise RuntimeError(
                f"the snapshot has no OSV records for {name}'s commit "
                f"{pin.get('commit')}; rebuild with --refresh --build-snapshot")
        return records, pin
    if ref is None:
        raise OsvFeedError(f"cannot form the git ref for {name} {version} "
                           f"from osv_ref {meta.get('osv_ref')!r}")
    sha = resolve_commit(repo, ref)
    raw = fetch_osv_commit(sha, refresh=refresh, offline=offline)
    pin = {"pin": version, "ref": ref, "repo": repo, "commit": sha}
    if collect_osv is not None:
        collect_osv["pins"][name] = pin
        collect_osv["commits"][sha] = raw
    return [minimize_osv_record(r) for r in raw], pin


def print_table(results, severity, fail_on=None):
    width = 88
    print("=" * width)
    print(f"  Vendored C/C++ CVE scan ({PRODUCT}) — severity >= {severity}")
    print(f"  CVEs filtered to those published after each dep's pinned release_date")
    print("=" * width)
    total_findings = 0
    for r in results:
        dep = r["dep"]
        ver = r.get("version", "?")
        if r.get("error"):
            print(f"\n[!] {dep} {ver}: {r['error']}")
            continue
        if r.get("skipped") == "N/A":
            print(f"\n[-] {dep} {ver}: CPE N/A — {r.get('justification', '')[:64]}")
            continue
        fs = r["findings"]
        total_findings += len(fs)
        tag = "OK " if not fs else "!! "
        osv = (f"  osv={r['osv_records']}@{r['osv_commit'][:12]}"
               if "osv_commit" in r else "")
        cpes = ", ".join([r["cpe"]] + r.get("cpe_aliases", []))
        print(f"\n[{tag}] {dep} {ver}  ({cpes})  "
              f"candidates={r.get('candidate_cves', 0)}{osv}  "
              f"post-release-findings={len(fs)}")
        status = r.get("osv_feed_status")
        if status and status != "ok":
            print(f"      WARNING: upstream OSV feed {r['osv_feed']} {status}")
        for f in fs:
            if f.get("source") == "OSV":
                aka = f" ({', '.join(f['aliases'])})" if f.get("aliases") else ""
                basis = {"cvss_v3": "CVSS", "label": "label",
                         "fallback": "fallback"}[f["severity_basis"]]
                print(f"      {f['cve']}{aka}  OSV {basis} {f['score']} "
                      f"({f['severity']})  {f['published'][:10]}")
            else:
                print(f"      {f['cve']}  CVSS {f['score']} ({f['severity']})  "
                      f"{f['published'][:10]}")
            if f["description"]:
                print(f"         {f['description'][:96]}")
            if f.get("range_note"):
                print(f"         note: counted as affected, NVD's ranges "
                      f"do not exclude the pin: {f['range_note']}")
        for cid in r.get("ignores_inapplicable", []):
            print(f"      note: cve-ignore.yaml entry for {cid} not applied "
                  f"(pinned {ver} is below its fixed_in, unorderable, or not "
                  f"its pinned_version)")
        for cid in r.get("osv_fixed_in_overrides", []):
            print(f"      note: cve-ignore.yaml fixed_in entry for {cid} "
                  f"retires an OSV record that lists the pinned commit "
                  f"{r.get('osv_commit', '')[:12]} as affected; re-check the "
                  f"fix is in the pin")
        for oid in r.get("osv_ignores_inapplicable", []):
            print(f"      note: osv-ignore.yaml entry for {oid} not applied "
                  f"(it holds for another pinned_version, not {ver})")
    fixed_rows = [(r, f) for r in results for f in r.get("fixed_in_pin", [])]
    if fixed_rows:
        print("\n" + "-" * width)
        print(f"  Fixed in pin per upstream feed ({len(fixed_rows)}): published "
              f"after release_date, but the dep's")
        print("  own OSV feed records the pinned version as fixed. Not counted "
              "as findings.")
        print("-" * width)
        for r, f in fixed_rows:
            print(f"      {r['dep']} {r.get('version', '?')}  {f['cve']}  "
                  f"CVSS {f['score']} ({f['severity']})  "
                  f"{f['published'][:10]}  fixed={f['fixed']}")
    outside_rows = [(r, f) for r in results
                    for f in r.get("outside_nvd_range", [])]
    if outside_rows:
        print("\n" + "-" * width)
        print(f"  Outside NVD's affected range ({len(outside_rows)}): published "
              f"after release_date, but NVD's")
        print("  own configurations exclude the pinned version. Not counted "
              "as findings.")
        print("-" * width)
        for r, f in outside_rows:
            print(f"      {r['dep']} {r.get('version', '?')}  {f['cve']}  "
                  f"CVSS {f['score']} ({f['severity']})  {f['published'][:10]}")
            print(f"         NVD: {f.get('nvd_excluded_by', '')}")
    fallback = [(r["dep"], oid) for r in results
                for oid in r.get("severity_fallback", [])]
    if fallback:
        print("\n" + "-" * width)
        print(f"  Severity fallback ({len(fallback)}): OSV records with no CVSS "
              f"v3 score and no severity label,")
        print("  gated as HIGH: " + ", ".join(f"{d} {o}" for d, o in fallback))
    print("\n" + "=" * width)
    print(f"  TOTAL post-release findings (severity >= {severity}): {total_findings}")
    if fixed_rows:
        print(f"  Fixed in pin per upstream feed (not findings): {len(fixed_rows)}")
    if outside_rows:
        print(f"  Outside NVD's affected range (not findings): {len(outside_rows)}")
    if fail_on:
        print(f"  Gate: --fail-on {fail_on} — nonzero exit if findings exist.")
    else:
        print(f"  Report-only: exit 0 regardless of findings.")
    print("=" * width)
    return total_findings


def main():
    ap = argparse.ArgumentParser(description="Vendored C/C++ CVE matcher")
    ap.add_argument("--dep", action="append", default=[],
                    help="scan only these deps (repeatable)")
    ap.add_argument("--severity", choices=list(SEVERITY_FLOOR), default="medium")
    ap.add_argument("--refresh", action="store_true",
                    help="ignore cache; re-fetch NVD")
    ap.add_argument("--offline", action="store_true",
                    help="use only cached NVD responses; never hit the network")
    ap.add_argument("--snapshot", nargs="?", const=SNAPSHOT_PATH, default=None,
                    help="scan against the committed compact NVD snapshot "
                         f"(default file: {SNAPSHOT_PATH}); offline + fast. "
                         "This is the per-PR path.")
    ap.add_argument("--build-snapshot", nargs="?", const=SNAPSHOT_PATH, default=None,
                    help="after a (live/cache) scan, write the compact snapshot "
                         f"to this path (default: {SNAPSHOT_PATH}). Used by the "
                         "daily cron to refresh the committed mirror.")
    ap.add_argument("--allow-snapshot-shrink", action="store_true",
                    help="permit --build-snapshot to write FEWER CPEs than the "
                         "existing committed snapshot (default: refused — a "
                         "shrink is almost always an NVD fetch failure). Use "
                         "only for an intentional CPE removal.")
    ap.add_argument("--fail-on", choices=list(SEVERITY_FLOOR), default=None,
                    help="RATCHET TOGGLE: exit nonzero if any finding at/above "
                         "this severity exists (default: unset = report-only). "
                         "Flip the per-PR job to blocking by setting this. "
                         "Fail-closed: also exits nonzero if any dep could not "
                         "be evaluated (missing from snapshot / fetch error).")
    ap.add_argument("--json", default=DEFAULT_REPORT,
                    help=f"write JSON report here (default: {DEFAULT_REPORT})")
    args = ap.parse_args()

    snapshot = None
    snapshot_feeds = None
    snapshot_osv = None
    if args.snapshot:
        try:
            snapshot, snapshot_feeds = load_snapshot_doc(args.snapshot)
            snapshot_osv = load_snapshot_osv(args.snapshot)
            with open(args.snapshot) as f:
                generated = json.load(f).get("generated")
        except Exception as exc:  # noqa: BLE001
            print(f"ERROR: cannot load snapshot {args.snapshot}: {exc}",
                  file=sys.stderr)
            return 2
        status, msg = check_snapshot_age(generated, path=args.snapshot)
        in_actions = os.environ.get("GITHUB_ACTIONS") == "true"
        if status == "expired":
            print(f"ERROR: {msg}", file=sys.stderr)
            if in_actions:
                print(f"::error::{msg}")
            return 2
        if status == "warn":
            print(f"WARNING: {msg}", file=sys.stderr)
            if in_actions:
                print(f"::warning::{msg}")

    collect = {} if args.build_snapshot else None
    collect_feeds = {} if args.build_snapshot else None
    collect_osv = {} if args.build_snapshot else None
    try:
        results, _ = scan(deps_subset=set(args.dep) or None,
                          severity=args.severity, refresh=args.refresh,
                          offline=args.offline, snapshot=snapshot,
                          collect=collect, snapshot_feeds=snapshot_feeds,
                          collect_feeds=collect_feeds,
                          snapshot_osv=snapshot_osv, collect_osv=collect_osv)
    except NvdUnreachable as exc:
        # Soft-skip (exit 3): NVD was unreachable/rate-limited and the live
        # refresh could not complete. The committed snapshot is left untouched;
        # the caller (the daily report-only job) treats exit 3 as a warning, not
        # a failure, and skips committing a partial/empty snapshot. Genuine logic
        # errors do NOT reach here — they keep raising / returning nonzero below.
        print(f"\nNVD unreachable: {exc}", file=sys.stderr)
        print("Snapshot refresh could not complete; the committed snapshot is "
              "retained unchanged. (exit 3 = report-only soft-skip)",
              file=sys.stderr)
        return 3
    total = print_table(results, args.severity, fail_on=args.fail_on)

    os.makedirs(os.path.dirname(args.json) or ".", exist_ok=True)
    with open(args.json, "w") as f:
        json.dump({
            "generated": datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
            "severity_floor": args.severity,
            "total_findings": total,
            "total_fixed_in_pin": sum(
                len(r.get("fixed_in_pin", [])) for r in results),
            "severity_fallback": [
                {"dep": r["dep"], "id": oid} for r in results
                for oid in r.get("severity_fallback", [])],
            "results": results,
        }, f, indent=2)
    print(f"\nJSON report: {args.json}")

    # A refresh must not publish a snapshot with a hole in the OSV data: a dep
    # whose pin could not be resolved or queried would fail every PR closed.
    if args.build_snapshot:
        osv_errors = [r for r in results
                      if str(r.get("error", "")).startswith("OSV:")]
        if osv_errors:
            for r in osv_errors:
                msg = f"{r['dep']} {r.get('version', '?')}: {r['error']}"
                print(f"ERROR: {msg}", file=sys.stderr)
                if os.environ.get("GITHUB_ACTIONS") == "true":
                    print(f"::error::{msg}")
            print("ERROR: the OSV data is incomplete; the snapshot was not "
                  "written. Fix osv_git/osv_ref in cpe-map.yaml and re-run.",
                  file=sys.stderr)
            return 1

    if args.build_snapshot:
        try:
            snap = build_snapshot(collect, args.build_snapshot,
                                  allow_shrink=args.allow_snapshot_shrink,
                                  feeds=collect_feeds, osv=collect_osv)
        except NvdUnreachable as exc:  # defensive: scan() raises first in practice
            print(f"\nNVD unreachable: {exc}", file=sys.stderr)
            print("Committed snapshot retained unchanged. "
                  "(exit 3 = report-only soft-skip)", file=sys.stderr)
            return 3
        except RuntimeError as exc:
            # Genuine data regression (the no-shrink guard tripping on a real CPE
            # loss / removal that was NOT caused by an upstream outage) or another
            # build error. This MUST fail loudly — it is exactly the degradation
            # the guard exists to catch. Exit 1, not the soft-skip 3.
            print(f"\nERROR: snapshot build failed: {exc}", file=sys.stderr)
            return 1
        n_cves = sum(len(v) for v in snap["cpes"].values())
        print(f"Snapshot written: {args.build_snapshot} "
              f"({len(snap['cpes'])} CPEs, {n_cves} CVEs, "
              f"{len(snap.get('osv_feeds', {}))} OSV feed(s), "
              f"{len(snap.get('osv_pins', {}))} OSV pin(s), "
              f"{sum(len(v) for v in snap.get('osv_commits', {}).values())} "
              f"OSV record(s))")

    # Ratchet: only --fail-on makes the gate blocking. Default stays report-only.
    if args.fail_on:
        # Fail-closed: a dep we could not evaluate (CPE missing from the
        # snapshot, NVD fetch error, no cpe-map entry) is an UNKNOWN, not a
        # pass. Treating it as clean is exactly how an empty/degraded snapshot
        # silently disabled this gate. A blocking run must be able to evaluate
        # every dep.
        unevaluated = [r["dep"] for r in results if r.get("error")]
        if unevaluated:
            print(f"\nFAIL (fail-closed): {len(unevaluated)} dep(s) could not be "
                  f"evaluated under --fail-on: {', '.join(unevaluated)}. "
                  f"The snapshot is incomplete or NVD was unreachable — refusing "
                  f"to report clean. Rebuild the snapshot (--refresh "
                  f"--build-snapshot) and retry.", file=sys.stderr)
            return 1
        # Re-evaluate at the requested gate severity (independent of --severity).
        gate_floor = SEVERITY_FLOOR[args.fail_on]
        gate_hits = sum(
            1 for r in results for f in r.get("findings", [])
            if (f.get("score") or 0) >= gate_floor)
        if gate_hits > 0:
            print(f"\nFAIL: {gate_hits} finding(s) at/above '{args.fail_on}' "
                  f"(--fail-on). Exiting nonzero.", file=sys.stderr)
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
