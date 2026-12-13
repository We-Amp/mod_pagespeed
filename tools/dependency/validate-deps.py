#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Completeness gate for the vendored-C/C++ CVE matcher.

The anti-drift guard, modeled on Envoy's tools/dependency/validate.py: every
vendored C/C++ dependency declared in bazel/repositories.bzl (enumerated by
generate-sbom.py's CPP_DEPS) MUST carry a cpe-map.yaml entry with:

  * a `release_date` (ISO YYYY-MM-DD), AND
  * either a real `cpe` (`cpe:2.3:a:vendor:product` form) OR an explicit
    `cpe: "N/A"` accompanied by a non-empty `justification`.

A new C++ dep therefore cannot land unscanned — adding it to CPP_DEPS without a
cpe-map.yaml entry fails this gate. It also fails on the reverse drift (a
cpe-map.yaml entry for a dep no longer in CPP_DEPS) and on malformed entries.

Every dep must also carry an identity a vulnerability scanner can match it
on, so a component cannot sit in the SBOM unseen:

  * a real `cpe` (NVD; the SBOM emits it as a versioned cpe23Type reference,
    which grype matches), OR
  * a GitHub source repository (CPP_DEPS `repo`; the SBOM emits it as a
    pkg:github purl). OSV matches C/C++ sources through its GIT ecosystem,
    keyed by repository URL plus commit or tag. Neither OSV's purl lookup
    nor grype matches a pkg:github or pkg:generic purl (checked against
    api.osv.dev and grype on 2026-12-13), so another purl does not count, OR
  * an explicit `scan_exempt: "<reason>"` in cpe-map.yaml, for a component
    that truly has neither.

This checks that every component HAS an identity a scanner can match, not
that it is scanned: no scanner here queries OSV yet, so a component with only
a repository (cpe: "N/A") is not scanned until an OSV source is added.

Nothing declared escapes the list: every repository declared in
bazel/repositories.bzl (http_archive, git_repository, new_* and other
repository rules) and every bazel_dep in MODULE.bazel must be covered by a
CPP_DEPS entry or be listed in cpe-map.yaml `not_bundled:` with a reason. A
repository is covered when its declaration uses the entry's version constant
(or literal); a bazel_dep when the entry is named after it, resolves its
version from it, or names it in `bazel_module`. Modules that come in only
through other modules (Envoy's graph) are outside this check; see the README.

It also checks the version-scoped parts of the scan inputs:

  * a cpe-map.yaml `osv_feed` must be an https:// URL;
  * every cve-ignore.yaml entry must name an annotated dep (one with a pin
    and a cpe-map.yaml entry);
  * an entry with `pinned_version` must name the current pin exactly;
  * an entry with `fixed_in` must have a pinned version and fixed_in that are
    both dotted numerics, with pinned >= fixed_in (else INCONSISTENT: the
    entry claims a fix the pin does not carry, and the scanner is already
    ignoring it);
  * every entry must still suppress a finding when scanning the committed
    snapshot (tools/dependency/nvd-snapshot.json). One that suppresses
    nothing is STALE and must be pruned, the same rule as a stale cpe-map
    entry: NVD re-mapped or rejected the CVE, rescored it below the floor, the
    publish-date filter or the upstream feed drops it, or the entry was wrong.
    A dead suppression that stays would silently hide the CVE again if NVD
    ever re-lists it, without anyone re-reading the justification. Its text
    stays in git history for when that happens.

The snapshot moves only through the daily refresh PR (bot/nvd-snapshot-refresh,
opened by the scheduled CVE scan). An entry the refreshed data makes stale
fails that PR's completeness gate, and the refresh job lists it in the PR body;
prune it on that branch so the snapshot and the cleanup land together.

Fast and OFFLINE — runs on every PR/push (unlike cve_scan.py, which hits NVD on
a schedule).

Usage:
    tools/dependency/validate-deps.py [--snapshot PATH]
Exit 0 if complete and consistent; exit 1 (with ::error annotations) otherwise.
"""

import argparse
import os
import re
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
CPE_MAP_PATH = os.path.join(TOOLS_DIR, "dependency", "cpe-map.yaml")

sys.path.insert(0, TOOLS_DIR)
sys.path.insert(0, os.path.join(TOOLS_DIR, "dependency"))

import importlib.util  # noqa: E402

import bzlmod_versions  # noqa: E402  (tools/; MODULE.bazel call parser)

_spec = importlib.util.spec_from_file_location(
    "generate_sbom", os.path.join(TOOLS_DIR, "generate-sbom.py")
)
_gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_gen)

from cve_scan import (  # noqa: E402  (shared parsers + matcher)
    SNAPSHOT_PATH,
    _strip,
    load_cpe_map,
    load_cpp_deps,
    load_ignores,
    load_snapshot_doc,
    parse_version,
    scan,
)

# A `cpe:2.3:a:vendor:product` prefix (version part intentionally omitted).
CPE_RE = re.compile(r"^cpe:2\.3:[aoh]:[^:]+:[^:]+$")
ISO_DATE_RE = re.compile(r"^\d{4}-\d{2}-\d{2}$")
# A GitHub `owner/name` (generate-sbom.py CPP_DEPS `repo`).
GITHUB_REPO_RE = re.compile(r"^[\w.-]+/[\w.-]+$")


def err(msg):
    print(f"::error::{msg}", file=sys.stderr)


def check_ignores(ignores, pins, cpe_map, snapshot_path):
    """Validate every cve-ignore.yaml entry against the pins and the snapshot.

    Each entry must name an annotated dep; a `fixed_in` entry must agree with
    the pin; and every entry must still suppress a finding in the snapshot.
    Returns True if all entries pass.
    """
    ok = True
    candidates = {}
    for (cve, dep), entry in sorted(ignores.items()):
        fixed_in = entry.get("fixed_in")
        pin = pins.get(dep)
        if dep not in cpe_map or pin is None:
            err(f"cve-ignore.yaml: {cve} names dep '{dep}', which is not an "
                f"annotated C/C++ dep, so the entry can never suppress a "
                f"finding. Fix the dep name or prune the entry.")
            ok = False
            continue
        pinned = entry.get("pinned_version")
        if pinned and pinned != pin:
            err(f"cve-ignore.yaml: {cve} ({dep}) is INCONSISTENT: it holds "
                f"only for pinned_version {pinned}, but the pin is now {pin}, "
                f"so the entry is not applied. Re-triage the CVE at the new "
                f"pin and update or prune the entry.")
            ok = False
            continue
        if fixed_in:
            fv, pv = parse_version(fixed_in), parse_version(pin)
            if fv is None or pv is None:
                err(f"cve-ignore.yaml: {cve} ({dep}) fixed_in {fixed_in!r} vs "
                    f"pinned {pin!r}: not both dotted-numeric versions, so the "
                    f"entry can never apply. Drop fixed_in (and justify the "
                    f"entry another way) or fix the value.")
                ok = False
                continue
            if pv < fv:
                err(f"cve-ignore.yaml: {cve} ({dep}) is INCONSISTENT: fixed_in "
                    f"{fixed_in} is above the pinned {pin}, so the pin does not "
                    f"carry the fix and the entry is not applied. Bump the dep "
                    f"or re-triage the CVE.")
                ok = False
                continue
        candidates[(cve, dep)] = entry
    if not candidates:
        return ok

    snap_rel = os.path.relpath(snapshot_path, REPO_ROOT)
    try:
        cpes, feeds = load_snapshot_doc(snapshot_path)
    except Exception as exc:  # noqa: BLE001
        err(f"cannot load snapshot {snapshot_path} to check cve-ignore.yaml "
            f"entries for staleness: {exc}")
        return False
    results, _ = scan(deps_subset={d for _, d in candidates},
                      snapshot=cpes, snapshot_feeds=feeds)
    used = {(cve, r["dep"]) for r in results for cve in r.get("ignores_used", [])}
    errors = {r["dep"]: r["error"] for r in results if r.get("error")}
    skipped = {r["dep"] for r in results if r.get("skipped")}
    for (cve, dep) in sorted(candidates):
        fixed_in = candidates[(cve, dep)].get("fixed_in")
        label = f"{dep}, fixed_in {fixed_in}" if fixed_in else dep
        if dep in errors:
            err(f"cve-ignore.yaml: {cve} ({label}): cannot check for "
                f"staleness, the snapshot scan could not evaluate {dep}: "
                f"{errors[dep]}")
            ok = False
        elif dep in skipped:
            err(f"cve-ignore.yaml: {cve} ({label}) is STALE: {dep} has "
                f"cpe: \"N/A\" in cpe-map.yaml, so the scanner never matches "
                f"it and the entry suppresses nothing. Prune it.")
            ok = False
        elif (cve, dep) not in used:
            err(f"cve-ignore.yaml: {cve} ({label}) is STALE: it suppresses no "
                f"finding against {snap_rel}: NVD does not list the CVE "
                f"under {dep}'s CPE (re-mapped or never analyzed), rejected "
                f"or rescored it below the floor, or the publish-date filter "
                f"or upstream feed drops it. Prune it; the justification "
                f"stays in git history, and if NVD re-lists the CVE the scan "
                f"reports it again for re-triage.")
            ok = False
    return ok


REPOSITORIES_BZL = os.path.join(REPO_ROOT, "bazel", "repositories.bzl")
MODULE_BAZEL = os.path.join(REPO_ROOT, "MODULE.bazel")
# A call to a repository rule: http_archive, git_repository, new_git_repository,
# new_local_repository, http_file, http_jar, or any other *_archive /
# *_repository rule.
REPO_RULE_RE = re.compile(
    r"(?m)^[ \t]*((?:\w+_)?(?:archive|repository)|http_file|http_jar)\(")


def declared_repositories(text):
    """{name: call body} for every repository-rule call in a .bzl text."""
    text = re.sub(r"(?m)#.*$", "", text)
    out = {}
    for func in sorted(set(REPO_RULE_RE.findall(text))):
        for body in bzlmod_versions._calls(text, func):
            name = bzlmod_versions._kwarg(body, "name")
            if name:
                out[name] = body
    return out


def load_not_bundled(path=CPE_MAP_PATH):
    """cpe-map.yaml `not_bundled:` -> {name: reason}."""
    out, inside = {}, False
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line.strip() or line.lstrip().startswith("#"):
                continue
            if not line.startswith(" "):
                inside = line.strip() == "not_bundled:"
                continue
            if inside and ":" in line:
                key, _, value = line.strip().partition(":")
                out[key.strip()] = _strip(value)
    return out


def check_declared(repos, modules, cpp_deps, not_bundled):
    """Every declared repository and bazel_dep is in CPP_DEPS or not_bundled.

    `repos` is {name: call body} from bazel/repositories.bzl, `modules` the
    MODULE.bazel bazel_dep names. Returns True if all pass.
    """
    ok = True
    keys = []
    for dep in cpp_deps:
        spec = dep["version"]
        if "key" in spec:
            keys.append((dep["name"], r"\b" + re.escape(spec["key"]) + r"\b"))
        elif "literal" in spec:
            keys.append((dep["name"], re.escape(spec["literal"])))
    module_names = {}
    for dep in cpp_deps:
        for m in (dep["name"], dep["version"].get("module"),
                  dep.get("purl_module"), dep.get("bazel_module")):
            if m:
                module_names.setdefault(m, dep["name"])
    covered = set()
    for kind, names in (("repository", sorted(repos)), ("bazel_dep", modules)):
        for name in names:
            if kind == "repository":
                hit = next((d for d, rx in keys if re.search(rx, repos[name])), None)
            else:
                hit = module_names.get(name)
            reason = not_bundled.get(name)
            if hit and reason is not None:
                err(f"cpe-map.yaml not_bundled lists {kind} '{name}', but it "
                    f"is the CPP_DEPS dependency '{hit}'. Drop the "
                    f"not_bundled entry.")
                ok = False
            elif hit:
                covered.add(name)
            elif reason is None:
                where = ("bazel/repositories.bzl" if kind == "repository"
                         else "MODULE.bazel")
                err(f"{where} declares {kind} '{name}', which is neither a "
                    f"C/C++ dependency in generate-sbom.py CPP_DEPS (so it is "
                    f"not in the SBOM or the CVE scan) nor listed in "
                    f"cpe-map.yaml not_bundled: with a reason. Add it to "
                    f"CPP_DEPS and cpe-map.yaml, or list it as not bundled.")
                ok = False
            elif not reason.strip():
                err(f"cpe-map.yaml not_bundled entry '{name}' has no reason.")
                ok = False
    declared = set(repos) | set(modules)
    for name in sorted(set(not_bundled) - declared):
        err(f"cpe-map.yaml not_bundled entry '{name}' matches no repository "
            f"in bazel/repositories.bzl and no bazel_dep in MODULE.bazel "
            f"(stale). Prune it.")
        ok = False
    return ok


def check_cpe_versions(cpp_deps, cpe_map, pins):
    """A cpe-map.yaml `cpe_version` holds only for its `cpe_version_pin`.

    `pins` is {dep: resolved version}. Fails when the pin has moved since the
    release was verified, so the SBOM never claims a release for a commit
    nobody checked. Returns True if all pass.
    """
    ok = True
    for dep in cpp_deps:
        meta = cpe_map.get(dep["name"]) or {}
        if not (meta.get("cpe_version") or meta.get("cpe_version_pin")):
            continue
        try:
            _gen.cpe_release(dep, pins.get(dep["name"], ""), "", meta)
        except _gen.CpeVersionError as e:
            err(f"cpe-map.yaml: {e}")
            ok = False
    return ok


def check_identities(cpp_deps, cpe_map):
    """Every dep has a CPE, a GitHub repository (OSV GIT) or an exemption.

    An identity check only: a repository-only dep is not scanned until an
    OSV source exists.

    `cpp_deps` is generate-sbom.py's CPP_DEPS list. Returns True if all pass.
    """
    ok = True
    for dep in cpp_deps:
        name = dep["name"]
        meta = cpe_map.get(name)
        if meta is None:
            continue  # reported by the cpe-map coverage check
        has_cpe = bool(CPE_RE.match(meta.get("cpe") or ""))
        has_git = bool(GITHUB_REPO_RE.match(dep.get("repo") or ""))
        exempt = meta.get("scan_exempt")
        if exempt is not None and not exempt.strip():
            err(f"dependency '{name}' has an empty scan_exempt; give the "
                f"one-line reason it has neither a CPE nor a source "
                f"repository.")
            ok = False
        elif exempt and (has_cpe or has_git):
            err(f"dependency '{name}' is scan_exempt but has a "
                f"{'CPE' if has_cpe else 'GitHub repository'}; drop the "
                f"exemption so the scanners keep matching it.")
            ok = False
        elif not (has_cpe or has_git or exempt):
            err(f"dependency '{name}' has no identity a vulnerability scanner "
                f"can match: no NVD CPE in cpe-map.yaml and no GitHub "
                f"repository (owner/name) in generate-sbom.py CPP_DEPS (OSV "
                f"matches C/C++ sources by repository and commit). Add one, "
                f"or add "
                f"scan_exempt: \"<reason>\" to its cpe-map.yaml entry.")
            ok = False
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--snapshot", default=SNAPSHOT_PATH,
                    help="snapshot the cve-ignore.yaml staleness check scans "
                         f"(default: {SNAPSHOT_PATH})")
    args = ap.parse_args()

    cpp_deps = [d["name"] for d in _gen.CPP_DEPS]
    cpe_map = load_cpe_map(CPE_MAP_PATH)

    ok = True

    # 1. Every CPP_DEPS dep has a cpe-map entry.
    for name in cpp_deps:
        meta = cpe_map.get(name)
        if meta is None:
            err(f"dependency '{name}' (in generate-sbom.py CPP_DEPS / "
                f"bazel/repositories.bzl) has NO cpe-map.yaml entry — a new C++ "
                f"dep cannot land unscanned. Add a cpe + release_date (or "
                f"cpe: \"N/A\" + justification).")
            ok = False
            continue

        cpe = meta.get("cpe")
        rel = meta.get("release_date")

        if not rel or not ISO_DATE_RE.match(rel):
            err(f"dependency '{name}' has missing/invalid release_date "
                f"(got {rel!r}; expected YYYY-MM-DD).")
            ok = False

        if not cpe:
            err(f"dependency '{name}' has no cpe field.")
            ok = False
        elif cpe == "N/A":
            if not meta.get("justification"):
                err(f"dependency '{name}' has cpe: \"N/A\" but NO justification "
                    f"(justification is mandatory for N/A).")
                ok = False
        elif not CPE_RE.match(cpe):
            err(f"dependency '{name}' has malformed cpe {cpe!r} — expected "
                f"`cpe:2.3:a:vendor:product` (no version part) or \"N/A\".")
            ok = False

        feed = meta.get("osv_feed")
        if feed is not None and not feed.startswith("https://"):
            err(f"dependency '{name}' has osv_feed {feed!r} — expected an "
                f"https:// URL of the upstream project's OSV feed.")
            ok = False

    # 1b. Every dep has an identity a scanner can match (CPE or OSV GIT).
    if not check_identities(_gen.CPP_DEPS, cpe_map):
        ok = False

    # 1c. A recorded cpe_version still belongs to the pin.
    if not check_cpe_versions(_gen.CPP_DEPS, cpe_map, dict(load_cpp_deps())):
        ok = False

    # 1d. Every declared repository and bazel_dep is listed or not bundled.
    with open(REPOSITORIES_BZL) as f:
        repos = declared_repositories(f.read())
    modules = list(bzlmod_versions.load_declared(MODULE_BAZEL)[0])
    not_bundled = load_not_bundled()
    if not check_declared(repos, modules, _gen.CPP_DEPS, not_bundled):
        ok = False

    # 2. No stale cpe-map entries for deps no longer declared.
    extra = set(cpe_map) - set(cpp_deps)
    if extra:
        err(f"cpe-map.yaml has entries for deps NOT in CPP_DEPS "
            f"(stale): {sorted(extra)}")
        ok = False

    # 3. Every ignore entry names an annotated dep, agrees with the pin
    #    (fixed_in) and still suppresses a finding in the snapshot (not stale).
    ignores = load_ignores()
    if not check_ignores(ignores, dict(load_cpp_deps()), cpe_map,
                         args.snapshot):
        ok = False

    if ok:
        real = sum(1 for n in cpp_deps if cpe_map[n].get("cpe") not in (None, "N/A"))
        na = len(cpp_deps) - real
        git_only = sum(1 for d in _gen.CPP_DEPS
                       if cpe_map[d["name"]].get("cpe") in (None, "N/A")
                       and GITHUB_REPO_RE.match(d.get("repo") or ""))
        exempt = sum(1 for n in cpp_deps if cpe_map[n].get("scan_exempt"))
        print(f"OK: all {len(cpp_deps)} vendored C/C++ deps annotated "
              f"({real} with CPE, {na} N/A + justification; {git_only} of "
              f"those identified by source repository only, NOT scanned "
              f"until an OSV source exists; {exempt} scan_exempt); "
              f"{len(repos)} repositories.bzl repositories and "
              f"{len(modules)} bazel_deps listed or not bundled "
              f"({len(not_bundled)} not bundled); "
              f"{len(ignores)} cve-ignore.yaml entr"
              f"{'y' if len(ignores) == 1 else 'ies'} consistent and live.")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
