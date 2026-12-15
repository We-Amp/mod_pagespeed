#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""Apply OpenVEX not_affected/fixed suppressions to a grype JSON report, then
fail on any remaining finding at/above a severity cutoff.

Why this exists (issue: Security Gates repo-wide red):
grype's built-in ``--vex`` only works when the scan *source* is a directory or
image — it errors ``source type not supported for VEX`` on an ``sbom:`` source,
which is exactly how the Security Gates scan the committed SPDX SBOM. So we run
grype WITHOUT ``--vex`` and apply the OpenVEX statements here instead. The
OpenVEX file (``sbom/*.vex.json``, validated by validate-vex.py) stays the single
source of truth.

Matching:
  * grype may report a namespaced id (e.g. ``BIT-nginx-2026-48142``) whose CVE
    alias lives in ``relatedVulnerabilities`` — we match on the id OR any alias.
  * the package is matched by purl: a statement applies only when one of its
    product purls equals the ``purl`` grype reports for the artifact (the SBOM
    package's purl), compared without qualifiers or subpath and with the
    type, namespace and name case-folded. tools/generate-sbom.py gives every
    package a purl and tools/ci/validate-vex.py requires each product naming
    an SBOM package to be exactly that package's purl, so a statement keeps
    matching across SBOM regenerations and stops matching when the purl
    moves. A finding whose artifact has no purl is never suppressed.

Scope note: only ``products`` is read; OpenVEX ``subcomponents`` are ignored.
A statement for a dependency therefore names the dependency's purl as the
product (the nginx and Envoy statements), and its impact_statement must say
that the claim is about mod_pagespeed 1.1 artefacts, not the dependency itself.
"""
import argparse
import json
import re
import sys
import urllib.parse

# grype severity ordering (Unknown ranks below the cutoff so it never trips
# medium+, but it is still reported).
_SEV_RANK = {
    "negligible": 0, "low": 1, "medium": 2, "high": 3, "critical": 4,
    "unknown": -1,
}


def _rank(sev):
    return _SEV_RANK.get((sev or "unknown").strip().lower(), -1)


def normalize_purl(purl):
    """The comparable form of a purl, or None for anything that is not one.

    Qualifiers (?...) and subpath (#...) are dropped, percent-encoding is
    decoded, and the type, namespace and name are case-folded; the version
    is kept as written.
    """
    if not isinstance(purl, str) or not purl.startswith("pkg:"):
        return None
    body = re.split(r"[?#]", purl, maxsplit=1)[0]
    path, sep, version = body.rpartition("@")
    if not sep or "/" not in path:
        path, version = body, ""
    path = urllib.parse.unquote(path).lower().rstrip("/")
    return f"{path}@{urllib.parse.unquote(version)}" if version else path


def load_vex_suppressions(paths):
    """Return list of dicts: {vuln, name, version, justification} for
    not_affected / fixed statements."""
    out = []
    for path in paths:
        with open(path) as fh:
            doc = json.load(fh)
        for st in doc.get("statements", []):
            status = (st.get("status") or "").strip().lower()
            if status not in ("not_affected", "fixed"):
                continue
            vobj = st.get("vulnerability")
            if isinstance(vobj, dict):
                vuln = vobj.get("name")
            elif isinstance(vobj, str):
                vuln = vobj
            else:
                vuln = None
            if not vuln:
                continue
            just = st.get("justification") or st.get("impact_statement") or status
            for prod in st.get("products", []):
                pid = prod.get("@id") if isinstance(prod, dict) else prod
                purl = normalize_purl(pid)
                if purl:
                    out.append({"vuln": vuln.strip(), "purl": purl,
                                "justification": just})
    return out


def match_ids(match):
    ids = set()
    v = match.get("vulnerability") or {}
    if v.get("id"):
        ids.add(v["id"].strip())
    for rel in match.get("relatedVulnerabilities", []) or []:
        if rel.get("id"):
            ids.add(rel["id"].strip())
    return ids


def suppresses(supp, ids, art_purl):
    """True when the statement names this vulnerability and the artifact's
    purl. An artifact without a purl is never suppressed."""
    purl = normalize_purl(art_purl)
    return bool(purl) and supp["vuln"] in ids and supp["purl"] == purl


def self_test():
    """Matching cases: suppressed only on vulnerability + artifact purl."""
    supp = {"vuln": "CVE-1", "purl": normalize_purl(
        "pkg:github/PCRE2Project/pcre2@pcre2-10.49"), "justification": "x"}
    npm = {"vuln": "CVE-1", "purl": normalize_purl("pkg:npm/%40nuxt/schema@3.21.11"),
           "justification": "x"}
    cases = [
        # (name, statement, ids, artifact purl, want)
        ("same purl", supp, {"CVE-1"}, "pkg:github/PCRE2Project/pcre2@pcre2-10.49", True),
        ("case and qualifiers differ", supp, {"CVE-1"},
         "pkg:github/pcre2project/PCRE2@pcre2-10.49?download_url=x#sub", True),
        ("matched through an alias", supp, {"BIT-pcre2-1", "CVE-1"},
         "pkg:github/PCRE2Project/pcre2@pcre2-10.49", True),
        ("another vulnerability", supp, {"CVE-2"},
         "pkg:github/PCRE2Project/pcre2@pcre2-10.49", False),
        ("another purl version", supp, {"CVE-1"},
         "pkg:github/PCRE2Project/pcre2@pcre2-10.50", False),
        ("same name and versionInfo-style version", supp, {"CVE-1"},
         "pkg:github/PCRE2Project/pcre2@10.49", False),
        ("same name in another namespace", supp, {"CVE-1"},
         "pkg:github/someone/pcre2@pcre2-10.49", False),
        ("artifact without a purl", supp, {"CVE-1"}, "", False),
        ("artifact purl None", supp, {"CVE-1"}, None, False),
        ("percent-encoded scope", npm, {"CVE-1"}, "pkg:npm/@nuxt/schema@3.21.11", True),
    ]
    failed = [name for name, st, ids, purl, want in cases
              if suppresses(st, ids, purl) != want]
    if normalize_purl("pkg:generic/aom") != "pkg:generic/aom" or normalize_purl("aom") is not None:
        failed.append("normalize_purl edge cases")
    for name in failed:
        print(f"FAIL: {name}", file=sys.stderr)
    if failed:
        return 1
    print(f"OK: all {len(cases)} apply-vex self-test cases behave as specified.")
    return 0


def main(argv=None):
    if argv is None:
        argv = sys.argv[1:]
    if argv == ["--self-test"]:
        return self_test()
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--grype", required=True, help="grype JSON report")
    ap.add_argument("--vex", action="append", default=[],
                    help="OpenVEX file (repeatable; optional)")
    ap.add_argument("--fail-on", default="medium",
                    help="severity cutoff: negligible|low|medium|high|critical")
    args = ap.parse_args(argv)

    with open(args.grype) as fh:
        report = json.load(fh)
    matches = report.get("matches", []) or []
    supps = load_vex_suppressions([p for p in args.vex if p])
    cutoff = _rank(args.fail_on)

    suppressed, remaining = [], []
    for m in matches:
        v = m.get("vulnerability") or {}
        a = m.get("artifact") or {}
        ids = match_ids(m)
        name, version = a.get("name"), a.get("version")
        hit = next((s for s in supps if suppresses(s, ids, a.get("purl"))), None)
        row = {"id": v.get("id"), "sev": v.get("severity"),
               "pkg": f"{name}@{version}" + ("" if a.get("purl") else " (no purl)"),
               "aliases": sorted(ids - {v.get('id')})}
        if hit:
            row["justification"] = hit["justification"]
            suppressed.append(row)
        else:
            remaining.append(row)

    print(f"grype matches: {len(matches)}  vex-suppressed: {len(suppressed)}  "
          f"remaining: {len(remaining)}  (fail-on: {args.fail_on})")
    if suppressed:
        print("\n-- VEX-suppressed (documented not_affected/fixed) --")
        for r in suppressed:
            al = f" [aka {', '.join(r['aliases'])}]" if r["aliases"] else ""
            print(f"  SUPPRESSED {r['id']}{al} {r['sev']} {r['pkg']}")
            print(f"             ↳ {r['justification']}")
    if remaining:
        print("\n-- Remaining findings --")
        for r in remaining:
            al = f" [aka {', '.join(r['aliases'])}]" if r["aliases"] else ""
            print(f"  {r['sev']:9} {r['id']}{al} {r['pkg']}")

    failing = [r for r in remaining if _rank(r["sev"]) >= cutoff]
    if failing:
        print(f"\nFAIL: {len(failing)} finding(s) at/above '{args.fail_on}' "
              f"not covered by VEX:")
        for r in failing:
            print(f"  {r['sev']} {r['id']} {r['pkg']}")
        return 1
    print(f"\nPASS: no unsuppressed findings at/above '{args.fail_on}'.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
