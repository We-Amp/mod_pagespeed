#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Report-only advisory scan of the Envoy filter's dependency graph.

The source-only Envoy filter (//pagespeed/envoy:pagespeed_filter.so) builds
against Envoy's module graph, and most of the modules in that graph are not
in the SBOM, cpe-map.yaml or the per-pull-request CVE scan (see the README,
"Honest limitations"). This script reports the OSV.dev records for the
external repositories that graph actually links. It never fails on a
finding: it is a report, not a gate.

Input is the label output of

    bazel cquery 'config(kind("cc_", deps(//pagespeed/envoy:pagespeed_filter.so)), target)' \\
        --config=envoy-filter --output=label

(the nightly envoy-filter job writes it), so build tools and other
execution-configuration dependencies are left out. Each external repository
in it is classified:

  * a module the SBOM lists (generate-sbom.py CPP_DEPS): scanned by the
    per-pull-request gate, so only named here;
  * a registry module (version from MODULE.bazel.lock): its source.json is
    read from the registry, the GitHub repository and tag or commit are taken
    from the archive URL, the tag is resolved to a commit, and OSV.dev is
    queried by that commit (the same query cve_scan.py makes for osv_git);
  * anything else (a module extension's repository, an override without a
    registry source, a source that is not a GitHub archive): listed as not
    scanned, with the reason, so a gap is never shown as a clean row.

Usage:
    tools/dependency/envoy_filter_deps.py --labels FILE [--lock MODULE.bazel.lock]
        [--markdown OUT] [--json OUT]

Exit status: 0 whenever a report was written (findings included); 2 on a
usage error or unreadable input.
"""

import argparse
import json
import os
import re
import sys
import urllib.error
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
REPO_ROOT = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)

import cve_scan  # noqa: E402  (shared OSV helpers + generate-sbom.py)

LOCK_PATH = os.path.join(REPO_ROOT, "MODULE.bazel.lock")
TARGET = "//pagespeed/envoy:pagespeed_filter.so"

# An external repository in a cquery label: @@canonical//pkg:name or
# @canonical//pkg:name.
REPO_RE = re.compile(r"^@@?([^/\s]*)//")
# Archive URLs on GitHub: /archive/<ref>.tar.gz, /archive/refs/tags/<ref>.zip,
# /releases/download/<tag>/<file>.
GITHUB_ARCHIVE_RE = re.compile(
    r"^https://github\.com/([\w.-]+)/([\w.-]+)/"
    r"(?:archive/(?:refs/tags/)?(?P<ref>.+?)\.(?:tar\.gz|tgz|tar\.xz|tar\.bz2|zip)"
    r"|releases/download/(?P<tag>[^/]+)/[^/]+)$"
)


def external_repos(labels_text):
    """The canonical names of the external repositories in cquery labels."""
    repos = set()
    for line in labels_text.splitlines():
        m = REPO_RE.match(line.strip())
        if m and m.group(1):
            repos.add(m.group(1))
    return repos


def selected_modules(lock):
    """{module: [(version, registry base URL)]} for the modules the lock
    resolved (a source.json is fetched only for a selected module)."""
    out = {}
    for key in lock.get("registryFileHashes", {}):
        m = re.match(r"^(.*)/modules/([^/]+)/([^/]+)/source\.json$", key)
        if m:
            out.setdefault(m.group(2), []).append((m.group(3), m.group(1)))
    return out


def listed_names(cpp_deps):
    """{module or repository name: CPP_DEPS dependency} for the SBOM's list."""
    out = {}
    for dep in cpp_deps:
        for n in (dep["name"], dep["version"].get("module"),
                  dep.get("purl_module"), dep.get("bazel_module")):
            if n:
                out.setdefault(n, dep["name"])
    return out


def classify(repo, modules, listed):
    """-> (kind, module, detail) for one canonical repository name.

    kind is "listed", "module", "extension" or "builtin".
    """
    if "+" not in repo:
        return "builtin", repo, "Bazel's own repository"
    module, _, rest = repo.partition("+")
    if rest:
        # module+extension+name (or +extension+name for the root module).
        name = rest.split("+")[-1]
        if module == "" and name in listed:
            return "listed", name, f"listed as {listed[name]}"
        return "extension", repo, "a module extension's repository"
    if module in listed:
        return "listed", module, f"listed as {listed[module]}"
    if module not in modules:
        return "extension", module, "no registry source in MODULE.bazel.lock (an override)"
    return "module", module, ""


def github_source(url):
    """(https://github.com/owner/repo, ref) for a GitHub archive URL, else None."""
    m = GITHUB_ARCHIVE_RE.match(url or "")
    if not m:
        return None
    return f"https://github.com/{m.group(1)}/{m.group(2)}", m.group("ref") or m.group("tag")


def fetch_source_json(base, module, version):
    url = f"{base}/modules/{module}/{version}/source.json"
    req = urllib.request.Request(url, headers={"User-Agent": cve_scan.USER_AGENT})
    with urllib.request.urlopen(req, timeout=60) as resp:
        return json.load(resp)


def scan_module(module, versions, fetch=fetch_source_json,
                resolve=cve_scan.resolve_commit, osv=cve_scan.fetch_osv_commit):
    """One report row per selected version of a registry module."""
    rows = []
    for version, base in sorted(versions):
        row = {"module": module, "version": version, "status": "not scanned",
               "detail": "", "records": []}
        rows.append(row)
        try:
            src = fetch(base, module, version)
            urls = src.get("urls") or ([src["url"]] if src.get("url") else [])
            gh = next((g for g in map(github_source, urls) if g), None)
            if gh is None:
                row["detail"] = f"source is not a GitHub archive ({(urls or ['none'])[0]})"
                continue
            repo_url, ref = gh
            sha = resolve(repo_url, ref)
            recs = [cve_scan.minimize_osv_record(v) for v in osv(sha)]
        except (cve_scan.OsvUnreachable, cve_scan.OsvFeedError) as exc:
            row["detail"] = f"OSV query failed: {exc}"
            continue
        except (urllib.error.URLError, OSError, ValueError, KeyError) as exc:
            row["detail"] = f"cannot read source.json: {exc}"
            continue
        row["status"] = "scanned"
        row["detail"] = f"{repo_url} @ {ref} ({sha[:12]})"
        for rec in recs:
            if rec.get("withdrawn"):
                continue
            score, sev, basis = cve_scan.osv_record_severity(rec)
            cves = [a for a in [rec["id"]] + rec.get("aliases", []) if a.startswith("CVE-")]
            row["records"].append({"id": rec["id"], "cves": cves, "severity": sev,
                                   "basis": basis, "summary": rec.get("summary", "")})
    return rows


def build_report(labels_text, lock, cpp_deps, **scan_kw):
    repos = external_repos(labels_text)
    modules = selected_modules(lock)
    listed = listed_names(cpp_deps)
    report = {"target": TARGET, "repositories": len(repos), "rows": []}
    seen = set()
    for repo in sorted(repos):
        kind, name, detail = classify(repo, modules, listed)
        if (kind, name) in seen:
            continue
        seen.add((kind, name))
        if kind == "module":
            report["rows"] += scan_module(name, modules[name], **scan_kw)
        elif kind != "builtin":
            report["rows"].append({"module": name, "version": "", "records": [],
                                   "status": "listed" if kind == "listed" else "not scanned",
                                   "detail": detail})
    return report


def markdown(report):
    rows = report["rows"]
    count = lambda s: sum(1 for r in rows if r["status"] == s)  # noqa: E731
    hits = [r for r in rows if r["records"]]
    out = [
        "## Envoy filter dependency advisories (report only)",
        "",
        f"`{report['target']}` links {report['repositories']} external repositories "
        f"(target configuration, C/C++ rules). Registry modules queried in OSV.dev by "
        f"commit: {count('scanned')}, with records: {len(hits)}. Listed in the SBOM "
        f"(scanned by the pull-request gate): {count('listed')}. Not scanned: "
        f"{count('not scanned')}. This report never fails the job.",
        "",
    ]
    if hits:
        out += ["| Module | Version | Record | CVE | Severity | Summary |",
                "|---|---|---|---|---|---|"]
        for r in hits:
            for rec in r["records"]:
                summary = rec["summary"].replace("|", "/").replace("`", "'")
                out.append(f"| {r['module']} | {r['version']} | {rec['id']} | "
                           f"{', '.join(rec['cves']) or '-'} | {rec['severity']}"
                           f"{' (no score)' if rec['basis'] == 'fallback' else ''} | "
                           f"{summary} |")
        out.append("")
    gaps = [r for r in rows if r["status"] == "not scanned"]
    if gaps:
        out += ["<details><summary>Not scanned</summary>", "",
                "| Module or repository | Version | Reason |", "|---|---|---|"]
        out += [f"| {r['module']} | {r['version'] or '-'} | "
                f"{r['detail'].replace('|', '/').replace('`', chr(39))} |" for r in gaps]
        out += ["", "</details>", ""]
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--labels", required=True, help="cquery --output=label output")
    ap.add_argument("--lock", default=LOCK_PATH)
    ap.add_argument("--markdown", help="write the Markdown report here (default: stdout)")
    ap.add_argument("--json", help="also write the report as JSON here")
    args = ap.parse_args()
    try:
        with open(args.labels) as f:
            labels = f.read()
        with open(args.lock) as f:
            lock = json.load(f)
    except (OSError, ValueError) as exc:
        print(f"::error::cannot read the input: {exc}", file=sys.stderr)
        return 2
    if not external_repos(labels):
        print("::error::the label file names no external repository; the "
              "cquery did not run or failed", file=sys.stderr)
        return 2
    report = build_report(labels, lock, cve_scan._gen.CPP_DEPS)
    text = markdown(report)
    if args.markdown:
        with open(args.markdown, "w") as f:
            f.write(text)
    else:
        sys.stdout.write(text)
    if args.json:
        with open(args.json, "w") as f:
            json.dump(report, f, indent=2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
