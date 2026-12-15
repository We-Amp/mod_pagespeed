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

Every dep must also name its OSV source: `osv_git` (an https:// repository
the scan resolves the pin in, with an `osv_ref` tag template unless the pin
is a commit) or `osv_none` with a reason. A dep with cpe "N/A" must have
`osv_git`, since OSV is then its only source.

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

This checks that every component HAS an identity a scanner can match. That
a component is actually scanned is checked below: every dep names its OSV
source (`osv_git`, or `osv_none` with a reason), and one with cpe "N/A" must
have `osv_git`, since OSV by commit is then its only source.

Nothing declared escapes the list. Every tracked MODULE.bazel and .bzl file
is parsed with comments and strings masked, and every bazel_dep, http_file,
http_jar and *_archive / *_repository call (anywhere on a line, inside
maybe(), arguments in any order, either quote style), every call of a rule
bound with use_repo_rule / repository_rule, and every use_repo name must be
covered by a CPP_DEPS entry or be listed in cpe-map.yaml `not_bundled:` with a
reason. The parser fails closed: a missing or non-literal name, unbalanced
parentheses, a load() that renames a rule, a rule used other than as a named
call, or an unacknowledged MODULE.bazel extension, include or override is an
error. A repository is covered when its name is the entry's name or module,
or its call uses the entry's version constant as an identifier; a bazel_dep
when the entry is named after it, resolves its version from it, or names it
in `bazel_module`.
Modules that come in only through other modules (Envoy's graph) are outside
this check; see the README.

Nothing else may change where sources come from without the same review:

  * an override with a source argument (urls, strip_prefix, commit, ...) must
    be in OVERRIDE_SOURCES and fetch that listed dependency's pin from its
    GitHub repository; a local_path_override must stay inside the tree;
  * a repository-rule download(), download_and_extract(), extract() or
    execute() in a scanned .bzl file must be in CTX_ACKNOWLEDGED;
  * a --registry, --override_repository, --override_module, --vendor_dir or
    --distdir flag in a tracked .bazelrc must be in BAZELRC_ACKNOWLEDGED.

An acknowledgement that matches nothing is an error (stale).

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

osv-ignore.yaml (OSV records found by commit) is held to the same rules: every
entry names a dep with an `osv_git`, its `pinned_version` must be the current
pin (else INCONSISTENT: the entry no longer applies), and it must still
suppress a record in the snapshot (else STALE).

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
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools")
CPE_MAP_PATH = os.path.join(TOOLS_DIR, "dependency", "cpe-map.yaml")
REMOVALS_PATH = os.path.join(TOOLS_DIR, "dependency",
                             "nvd-snapshot-removals.json")

sys.path.insert(0, TOOLS_DIR)
sys.path.insert(0, os.path.join(TOOLS_DIR, "dependency"))

import importlib.util  # noqa: E402

_spec = importlib.util.spec_from_file_location(
    "generate_sbom", os.path.join(TOOLS_DIR, "generate-sbom.py")
)
_gen = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(_gen)

import check_snapshot_refresh  # noqa: E402  (removals file reader)
from cve_scan import (  # noqa: E402  (shared parsers + matcher)
    SNAPSHOT_PATH,
    _strip,
    load_cpe_map,
    load_cpp_deps,
    load_ignores,
    load_osv_ignores,
    load_snapshot_doc,
    load_snapshot_osv,
    osv_ref_for,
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
        osv = load_snapshot_osv(snapshot_path)
    except Exception as exc:  # noqa: BLE001
        err(f"cannot load snapshot {snapshot_path} to check cve-ignore.yaml "
            f"entries for staleness: {exc}")
        return False
    results, _ = scan(deps_subset={d for _, d in candidates},
                      snapshot=cpes, snapshot_feeds=feeds, snapshot_osv=osv)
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


MODULE_BAZEL = os.path.join(REPO_ROOT, "MODULE.bazel")

# A call of a repository rule: bazel_dep, http_file, http_jar, or any rule
# named *_archive / *_repository (http_archive, new_git_repository, ...), and
# maybe(), which calls the rule given as its first argument. A rule bound to
# another name (x = use_repo_rule(...) / repository_rule(...)) is added to
# this pattern, so its calls are checked as well.
RULE_NAME = r"(?:bazel_dep|http_file|http_jar|\w*_archive|\w*_repository)"
BINDING_RE = re.compile(
    r"^[ \t]*(\w+)\s*=\s*(?:use_repo_rule|repository_rule)\s*\(", re.M)
LOAD_RE = re.compile(r"\bload\s*\(")
# The only load() from another repository allowed in a file the module
# extension loads: Bazel's own repository rules.
BAZEL_TOOLS_REPO_RULES = "@bazel_tools//tools/build_defs/repo:"
USE_REPO_RE = re.compile(r"\buse_repo\s*\(")


def build_files(root=REPO_ROOT):
    """Every tracked MODULE.bazel and .bzl file, relative to `root`."""
    try:
        out = subprocess.run(
            ["git", "-C", root, "ls-files", "*.bzl", "MODULE.bazel",
             "*/MODULE.bazel"],
            capture_output=True, text=True, check=True).stdout.split()
    except (OSError, subprocess.CalledProcessError):
        out = []
        for d, dirs, files in os.walk(root):
            dirs[:] = [x for x in dirs
                       if not x.startswith((".", "bazel-")) and x != "node_modules"]
            for f in files:
                if f.endswith(".bzl") or f == "MODULE.bazel":
                    out.append(os.path.relpath(os.path.join(d, f), root))
    return sorted(set(out))


def load_build_texts(root=REPO_ROOT):
    texts = {}
    for rel in build_files(root):
        with open(os.path.join(root, rel)) as f:
            texts[rel] = f.read()
    return texts


def mask(text):
    """Blank out comments and the contents of string literals (quotes kept),
    so offsets still line up with `text` and nothing inside a string or a
    comment is read as code. Handles ' " and triple-quoted strings."""
    out = list(text)
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c == "#":
            while i < n and text[i] != "\n":
                out[i] = " "
                i += 1
            continue
        if c in "\"'":
            q = text[i:i + 3] if text[i:i + 3] in ('"' * 3, "'" * 3) else c
            i += len(q)
            while i < n and not text.startswith(q, i):
                if text[i] == "\\":
                    out[i] = " "
                    i += 1
                if i < n and text[i] != "\n":
                    out[i] = " "
                i += 1
            i += len(q)
            continue
        i += 1
    return "".join(out)


def call_span(masked, open_paren):
    """(start, end) of the argument text of the call whose "(" is at
    open_paren, or None when the parentheses do not balance."""
    depth = 0
    for k in range(open_paren, len(masked)):
        if masked[k] in "([{":
            depth += 1
        elif masked[k] in ")]}":
            depth -= 1
            if depth == 0:
                return open_paren + 1, k
    return None


def top_level_kwargs(text, masked, start, end):
    """{keyword: value text} of the call arguments in [start, end)."""
    kwargs = {}
    depth = 0
    arg_start = start
    for k in range(start, end + 1):
        ch = masked[k] if k < end else ","
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            m = re.match(r"\s*(\w+)\s*=(?!=)", masked[arg_start:k])
            if m:
                kwargs[m.group(1)] = text[arg_start + m.end():k].strip()
            arg_start = k + 1
    return kwargs


def string_literal(value):
    """The string a value text holds, or None when it is not one literal."""
    m = re.fullmatch(r"(\"|')([^\"'\\]*)\1", value)
    return m.group(2) if m else None


# Top-level MODULE.bazel statements that change where code comes from. Each
# must be acknowledged here, with the reason, so a new extension, repository
# rule, include or override fails this check until someone looks at what it
# brings in. Keys: "use_extension <file> <name>", "use_repo_rule <file>
# <rule>", "include <label>", "<kind>_override <module>".
MODULE_ACKNOWLEDGED = {
    "use_extension @rules_python//python/extensions:python.bzl python":
        "the Python toolchain for build and test tooling; nothing shipped",
    "use_extension @envoy//bazel:extensions.bzl envoy_build_config_ext":
        "Envoy's extension-list repository, overridden by "
        "pagespeed_envoy_build_config",
    "use_extension //bazel:extensions.bzl non_bcr_deps":
        "our own extension; the files it loads are parsed by this check",
    "use_repo_rule @envoy//bazel:envoy_build_config.bzl "
    "default_envoy_build_config":
        "generates Envoy's extension list from "
        "bazel/envoy/extensions_build_config.bzl",
    "single_version_override rules_foreign_cc": "pins a build rule set",
    "single_version_override abseil-cpp": "abseil-cpp is listed",
    "single_version_override boringssl": "boringssl is listed (patched)",
    "single_version_override proxy-wasm-cpp-sdk":
        "Envoy's root-only override, copied; part of Envoy's graph",
    "single_version_override openssl":
        "Envoy's root-only override, copied; part of Envoy's graph",
    "local_path_override zlib":
        "the zlib alias module onto zlib-ng (third_party/zlib_alias_module)",
    "archive_override googleurl": "googleurl is listed (gurl)",
    "archive_override envoy": "Envoy is listed",
    "archive_override envoy_api": "the API protos from the same Envoy archive",
}
# Repositories named after a listed dependency whose call carries no pin, with
# the reason, keyed by (name, rule, file): only that one call is exempt, so
# the same name declared by another rule or in another file still needs the
# pin. Every other such repository must use the dependency's pin.
NAMED_WITHOUT_PIN = {
    ("nginx", "nginx_repository", "bazel/nginx.bzl"):
        "a local source tree (NGINX_PATH or the third_party/nginx "
        "submodule), not fetched; the version the SBOM lists is "
        "NGINX_VERSION in bazel/nginx.bzl",
}
# The repository-rule arguments a literal pin must appear in. Anywhere else
# in the call (a comment, a patch name, a build file) does not pin the
# source.
PIN_KWARGS = ("urls", "url", "strip_prefix", "tag", "version")


def string_values(text):
    """The contents of the string literals in `text`, comments skipped."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if c == "#":
            while i < n and text[i] != "\n":
                i += 1
            continue
        if c in "\"'":
            q = text[i:i + 3] if text[i:i + 3] in ('"' * 3, "'" * 3) else c
            j, buf = i + len(q), []
            while j < n and not text.startswith(q, j):
                if text[j] == "\\":
                    buf.append(text[j:j + 2])
                    j += 2
                    continue
                buf.append(text[j])
                j += 1
            out.append("".join(buf))
            i = j + len(q)
            continue
        i += 1
    return out


def carries_literal(body, literal):
    """True when `literal` is a whole token of a string in one of the
    PIN_KWARGS arguments of the call whose argument text is `body`."""
    kwargs = top_level_kwargs(body, mask(body), 0, len(body))
    # A whole token: 1.2 matches "x-1.2.tar.gz" and "v1.2", not "11.2",
    # "1.23" or "1.2.1".
    token = re.compile(r"(?:(?<![0-9A-Za-z.])|(?<=(?<![0-9A-Za-z])v))"
                       + re.escape(literal) + r"(?![0-9A-Za-z]|\.[0-9])")
    return any(token.search(v) for k in PIN_KWARGS if k in kwargs
               for v in string_values(kwargs[k]))
# Top-level MODULE.bazel calls that declare nothing by themselves.
MODULE_PLAIN_CALLS = {"module", "bazel_dep", "use_repo", "override_repo",
                      "register_toolchains", "register_execution_platforms"}
OVERRIDE_RE = re.compile(r"\w+_override")

# A MODULE.bazel override that fetches its module from somewhere else must
# fetch the source of a listed dependency: "<kind>_override <module>" ->
# the CPP_DEPS entry. Every URL must be on that entry's GitHub repository and
# carry its pin, a strip_prefix must carry the pin, and a commit must be the
# pin, so pointing an acknowledged override at another commit or another
# repository fails here instead of silently changing what the SBOM describes.
OVERRIDE_SOURCES = {
    "archive_override envoy": "envoy",
    "archive_override envoy_api": "envoy",
    "archive_override googleurl": "gurl",
}
# Override arguments that change where a module's source comes from.
OVERRIDE_SOURCE_KWARGS = ("url", "urls", "remote", "commit", "tag", "branch",
                          "registry", "strip_prefix")

# Repository-rule context calls that fetch or run something, in a scanned .bzl
# file. Each must be acknowledged here with the reason: "<path> <method>
# <first word>" (the first word is the first string of the command list for
# execute, else empty). There is no download() or download_and_extract()
# today; a new one would bring in code this check does not see.
CTX_FETCH_RE = re.compile(
    r"\.(download|download_and_extract|execute|extract)\s*\(")
CTX_ACKNOWLEDGED = {
    "bazel/nginx.bzl execute test":
        "test -d probes of the local nginx source tree; fetches nothing",
}

# Bazel flags in a tracked .bazelrc that change where sources come from.
# Each "<command[:config]> --<flag>=<value>" must be acknowledged here with
# the reason, so a new registry, override or vendor directory fails this
# check until someone looks at what it brings in.
BAZELRC_SOURCE_FLAGS = ("registry", "override_repository", "override_module",
                        "vendor_dir", "distdir")
BAZELRC_ACKNOWLEDGED = {
    "common --registry=https://bcr.bazel.build":
        "the Bazel Central Registry",
    "common --registry=https://raw.githubusercontent.com/envoyproxy/"
    "bazel-registry/8ef390e133ec41491e397681c91c30e9cda1395a":
        "Envoy's registry, pinned to the commit Envoy's own .bazelrc names",
    "common:vendored --override_repository=+non_bcr_deps+cyclone="
    "vendor/cyclone":
        "the vendored copy of the listed cyclone git_repository",
    "common:vendored --override_repository=+non_bcr_deps+aom_src=vendor/aom":
        "the vendored copy of the listed aom git_repository",
}


def _literal_args(text, masked, span):
    """The positional string-literal arguments of a call, in order."""
    out, depth, arg_start = [], 0, span[0]
    for k in range(span[0], span[1] + 1):
        ch = masked[k] if k < span[1] else ","
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        elif ch == "," and depth == 0:
            arg = text[arg_start:k].strip()
            if arg and not re.match(r"\w+\s*=(?!=)", arg):
                out.append(string_literal(arg))
            arg_start = k + 1
    return out


def _load_closure(texts, roots):
    """The .bzl files reachable through load() from `roots` (paths)."""
    seen, todo = set(), [r for r in roots if r in texts]
    while todo:
        path = todo.pop()
        if path in seen:
            continue
        seen.add(path)
        text, masked = texts[path], mask(texts[path])
        for m in LOAD_RE.finditer(masked):  # real load() calls, not comments
            label = re.match(r'\s*"(//|:)([^"]+)"', text[m.end():])
            if not label:
                continue
            if label.group(1) == "//":
                pkg, _, f = label.group(2).partition(":")
                target = os.path.join(pkg, f)
            else:
                target = os.path.join(os.path.dirname(path), label.group(2))
            target = os.path.normpath(target)
            if target in texts and target not in seen:
                todo.append(target)
    return seen


def _module_statements(text, masked, bound_ext, bound_rules, errors, acks):
    """Check every top-level MODULE.bazel statement against the allow-list."""
    pos = 0
    for m in re.finditer(r"(?m)^(?=\S)", masked):
        if m.start() < pos:
            continue
        line = f"MODULE.bazel:{text.count(chr(10), 0, m.start()) + 1}"
        stmt = re.match(
            r"(?:(\w+)\s*=\s*)?([\w.]+)\s*\(", masked[m.start():])
        if not stmt:
            errors.append(f"{line}: unrecognised top-level statement "
                          f"{text[m.start():m.start() + 40]!r}")
            pos = masked.find("\n", m.start()) + 1 or len(masked)
            continue
        target, func = stmt.group(1), stmt.group(2)
        open_paren = m.start() + stmt.end() - 1
        span = call_span(masked, open_paren)
        if span is None:
            errors.append(f"{line}: unbalanced {func}(")
            return
        pos = span[1] + 1
        args = _literal_args(text, masked, span)
        kwargs = top_level_kwargs(text, masked, *span)
        key = None
        if func in ("use_extension", "use_repo_rule"):
            if not target or len(args) < 2 or None in args[:2]:
                errors.append(f"{line}: {func}() must be assigned and name its "
                              f"file and symbol as string literals")
                continue
            key = f"{func} {args[0]} {args[1]}"
            (bound_ext if func == "use_extension" else bound_rules).add(target)
        elif target:
            errors.append(f"{line}: unrecognised top-level assignment "
                          f"'{target} = {func}(...)'")
            continue
        elif func == "include":
            key = f"include {args[0] if args else kwargs.get('label')}"
        elif OVERRIDE_RE.fullmatch(func):
            module = string_literal(kwargs.get("module_name", ""))
            if module is None:
                errors.append(f"{line}: {func}() module_name is not a string "
                              f"literal")
                continue
            key = f"{func} {module}"
        elif func in MODULE_PLAIN_CALLS or func in bound_rules:
            continue
        elif "." in func and func.split(".", 1)[0] in bound_ext:
            continue
        else:
            errors.append(f"{line}: unrecognised top-level call {func}()")
            continue
        acks.add(key)
        if key not in MODULE_ACKNOWLEDGED:
            errors.append(
                f"{line}: '{key}' is not acknowledged: a new extension, "
                f"repository rule, include or override can bring in code "
                f"this check does not see. Review it, then add it to "
                f"MODULE_ACKNOWLEDGED in validate-deps.py with the reason.")


def declarations(texts):
    """(decls, errors) for {path: text} of MODULE.bazel and .bzl files.

    decls is a list of {kind, name, where, body}: kind "bazel_dep",
    "repository" (a repository-rule call, maybe() included) or "use_repo" (a
    repository an extension makes visible). The parser fails closed; it is an
    error when:
      * a rule call's name is missing or not a string literal, or its
        parentheses do not balance;
      * a repository-rule token appears anywhere other than a parsed call,
        maybe()'s first argument, a binding or a def (an alias, a
        comprehension, a **kwargs call: anything the parser cannot name);
      * a load() renames a rule;
      * in a file the module extension loads, a call with a name argument is
        not a recognised repository rule (a custom or aliased rule), or a
        load() comes from another repository than Bazel's own repository
        rules;
      * a top-level MODULE.bazel statement is not allow-listed, or a
        use_extension / use_repo_rule / include / *_override is not in
        MODULE_ACKNOWLEDGED (or an acknowledged one is gone).
    """
    decls, errors = [], []
    masked = {path: mask(text) for path, text in texts.items()}
    bound = set()
    for path, m_text in masked.items():
        for m in BINDING_RE.finditer(m_text):
            if not re.fullmatch(RULE_NAME, m.group(1)):
                bound.add(m.group(1))
    names = RULE_NAME + "".join("|" + re.escape(b) for b in sorted(bound))
    call_re = re.compile(r"(?<![\w.])(?:native\.)?(" + names + r"|maybe)\s*\(")
    token_re = re.compile(r"(?<![\w.])(?:native\.)?(" + names + r")\b")
    ext_files = _load_closure(
        texts, [p for p in texts if p.endswith("/extensions.bzl")
                or p == "bazel/extensions.bzl"])
    any_call_re = re.compile(r"(?<![\w.])([A-Za-z_][\w.]*)\s*\(")

    for path, text in sorted(texts.items()):
        m_text = masked[path]
        accounted = set()

        def line_of(pos):
            return f"{path}:{text.count(chr(10), 0, pos) + 1}"

        for m in BINDING_RE.finditer(m_text):
            accounted.add(m.start(1))
        for m in re.finditer(r"\bdef\s+(\w+)", m_text):
            accounted.add(m.start(1))
        for m in call_re.finditer(m_text):
            func = m.group(1)
            line_start = m_text.rfind("\n", 0, m.start()) + 1
            if re.match(r"\s*def\s", m_text[line_start:m.start()] + " "):
                continue  # a function definition, not a call
            accounted.add(m.start(1))
            span = call_span(m_text, m.end() - 1)
            if span is None:
                errors.append(f"{line_of(m.start())}: unbalanced {func}(")
                continue
            if func == "maybe":
                first = re.match(r"\s*(?:native\.)?(\w+)", m_text[span[0]:span[1]])
                if not first or not re.fullmatch(names, first.group(1)):
                    errors.append(f"{line_of(m.start())}: maybe() whose first "
                                  f"argument is not a known repository rule")
                    continue
                accounted.add(span[0] + first.start(1))
            if "**" in m_text[span[0]:span[1]]:
                errors.append(f"{line_of(m.start())}: {func}() with **kwargs; "
                              f"the check cannot tell what it declares")
                continue
            kwargs = top_level_kwargs(text, m_text, *span)
            if "name" not in kwargs:
                errors.append(f"{line_of(m.start())}: {func}() with no "
                              f"name = argument")
                continue
            value = string_literal(kwargs["name"])
            if value is None:
                errors.append(
                    f"{line_of(m.start())}: {func}() name is not a "
                    f"string literal ({kwargs['name']}); the check cannot "
                    f"tell what it declares")
                continue
            decls.append({
                "kind": "bazel_dep" if func == "bazel_dep" else "repository",
                "name": value, "where": line_of(m.start()),
                "rule": first.group(1) if func == "maybe" else func,
                "path": path, "body": text[span[0]:span[1]]})
        # Every rule token must be one of the occurrences read above.
        for m in token_re.finditer(m_text):
            if re.match(r"\s*=(?!=)", m_text[m.end():]) and \
                    re.search(r"[(,]\s*$", m_text[:m.start()]):
                continue  # a keyword-argument name: f(..., rule = "x")
            if m.start(1) not in accounted:
                errors.append(
                    f"{line_of(m.start())}: '{m.group(1)}' used other than as "
                    f"a call with a literal name (an alias, a comprehension, "
                    f"a reference passed elsewhere); the check cannot tell "
                    f"what it declares")
        rule_targets = re.compile(names + "|maybe")
        for m in LOAD_RE.finditer(m_text):
            span = call_span(m_text, m.end() - 1)
            if span is None:
                errors.append(f"{line_of(m.start())}: unbalanced load(")
                continue
            label = (_literal_args(text, m_text, span) or [None])[0]
            if path in ext_files and label is not None and \
                    label.startswith("@") and \
                    not label.startswith(BAZEL_TOOLS_REPO_RULES):
                errors.append(
                    f"{line_of(m.start())}: load(\"{label}\") in {path}, "
                    f"which the module extension loads: only the "
                    f"{BAZEL_TOOLS_REPO_RULES} repository rules may come from "
                    f"another repository, because rules from elsewhere are "
                    f"not checked here")
            for key, value in top_level_kwargs(text, m_text, *span).items():
                target = string_literal(value) or ""
                if rule_targets.fullmatch(target) and key != target:
                    errors.append(f"{line_of(m.start())}: load() renames "
                                  f"{target} to '{key}'; its calls would not "
                                  f"be checked")
        if path in ext_files:
            for m in any_call_re.finditer(m_text):
                func = m.group(1)
                if func in ("def", "load", "maybe") or \
                        re.fullmatch(r"(?:native\.)?(?:" + names + ")", func):
                    continue
                line_start = m_text.rfind("\n", 0, m.start()) + 1
                if re.match(r"\s*def\s", m_text[line_start:m.start()] + " "):
                    continue
                span = call_span(m_text, m.end() - 1)
                if span is None:
                    continue
                inner = m_text[span[0]:span[1]]
                if "**" in inner or "name" in top_level_kwargs(
                        text, m_text, *span):
                    errors.append(
                        f"{line_of(m.start())}: {func}() with a name argument "
                        f"in {path}, which the module extension loads, is not "
                        f"a recognised repository rule (bazel_dep, http_file, "
                        f"http_jar, *_archive, *_repository, maybe, or a rule "
                        f"bound with repository_rule/use_repo_rule)")
        for m in USE_REPO_RE.finditer(m_text):
            span = call_span(m_text, m.end() - 1)
            if span is None:
                errors.append(f"{line_of(m.start())}: unbalanced use_repo(")
                continue
            # use_repo(ext, "a", "b", alias = "c"): the string arguments.
            for dq, sq in re.findall(r'"([^"]*)"|\'([^\']*)\'',
                                     text[span[0]:span[1]]):
                decls.append({"kind": "use_repo", "name": dq or sq,
                              "where": line_of(m.start()), "body": ""})
    if "MODULE.bazel" in texts:
        acks = set()
        _module_statements(texts["MODULE.bazel"], masked["MODULE.bazel"],
                           set(), set(bound), errors, acks)
        for key in sorted(set(MODULE_ACKNOWLEDGED) - acks):
            errors.append(f"MODULE_ACKNOWLEDGED entry '{key}' matches nothing "
                          f"in MODULE.bazel (stale). Prune it.")
    return decls, errors


def _string_list(value):
    """The strings of a literal string or a literal list of strings, or None
    when the value is anything else (a variable, a concatenation, ...)."""
    single = string_literal(value)
    if single is not None:
        return [single]
    m = re.fullmatch(r"\[\s*(.*?)\s*,?\s*\]", value, re.S)
    if not m:
        return None
    items = [string_literal(x.strip()) for x in m.group(1).split(",")
             if x.strip()]
    return None if None in items else items


def check_override_sources(text, cpp_deps, pins):
    """Errors for MODULE.bazel overrides that change where a module comes from.

    An override with a source argument (OVERRIDE_SOURCE_KWARGS) must be in
    OVERRIDE_SOURCES and fetch that dependency's pin from its repository; a
    local_path_override must point inside the source tree. `text` is the
    MODULE.bazel text, `pins` {dep: resolved version}.
    """
    errors = []
    masked = mask(text)
    deps = {d["name"]: d for d in cpp_deps}
    for m in re.finditer(r"(?m)^(\w+_override)\s*\(", masked):
        func = m.group(1)
        line = f"MODULE.bazel:{text.count(chr(10), 0, m.start()) + 1}"
        span = call_span(masked, m.end() - 1)
        if span is None:
            continue  # reported by declarations()
        kwargs = top_level_kwargs(text, masked, *span)
        module = string_literal(kwargs.get("module_name", ""))
        key = f"{func} {module}"
        if func == "local_path_override":
            path = string_literal(kwargs.get("path", ""))
            if path is None or os.path.isabs(path) or \
                    ".." in path.replace("\\", "/").split("/"):
                errors.append(f"{line}: {key} path must be a literal path "
                              f"inside the source tree")
            continue
        sources = sorted(k for k in OVERRIDE_SOURCE_KWARGS if k in kwargs)
        if not sources:
            continue
        dep_name = OVERRIDE_SOURCES.get(key)
        if dep_name is None:
            errors.append(
                f"{line}: '{key}' changes where the module comes from "
                f"({', '.join(sources)}), but is not in OVERRIDE_SOURCES in "
                f"validate-deps.py, so the check cannot tell which listed "
                f"dependency it fetches. Review it, then add it there.")
            continue
        dep, pin = deps.get(dep_name), pins.get(dep_name)
        if dep is None or not pin:
            errors.append(f"{line}: '{key}' names the CPP_DEPS dependency "
                          f"'{dep_name}', which has no pin")
            continue
        prefix = f"https://github.com/{dep.get('repo')}/".lower()
        bad = []
        for kw in ("url", "urls"):
            if kw not in kwargs:
                continue
            urls = _string_list(kwargs[kw])
            if not urls:
                bad.append(f"{kw} is not a literal string list")
                continue
            for url in urls:
                if not url.lower().startswith(prefix) or pin not in url:
                    bad.append(f"{kw} {url!r} is not {prefix}... at {pin}")
        for kw in ("strip_prefix", "commit"):
            if kw not in kwargs:
                continue
            value = string_literal(kwargs[kw])
            if value is None or pin not in value or \
                    (kw == "commit" and value != pin):
                bad.append(f"{kw} {kwargs[kw]} does not carry the pin {pin}")
        for kw in ("remote", "tag", "branch", "registry"):
            if kw in kwargs:
                bad.append(f"{kw} is not allowed (fetch the pinned archive)")
        for b in bad:
            errors.append(
                f"{line}: '{key}' must fetch the pinned source of the "
                f"CPP_DEPS dependency '{dep_name}': {b}. Move the pin and the "
                f"override together.")
    return errors


def check_ctx_fetches(texts):
    """Errors for repository-rule context calls that fetch or run something
    (download, download_and_extract, execute, extract) in any scanned .bzl
    file, unless CTX_ACKNOWLEDGED gives the reason. Also flags stale
    acknowledgements."""
    errors, seen = [], set()
    for path, text in sorted(texts.items()):
        masked = mask(text)
        for m in CTX_FETCH_RE.finditer(masked):
            method = m.group(1)
            span = call_span(masked, m.end() - 1)
            line = f"{path}:{text.count(chr(10), 0, m.start()) + 1}"
            if span is None:
                errors.append(f"{line}: unbalanced .{method}(")
                continue
            word = ""
            if method == "execute":
                first = re.match(r"\s*\[\s*(\"[^\"]*\"|'[^']*')",
                                 text[span[0]:span[1]])
                if not first:
                    errors.append(
                        f"{line}: .execute() whose command is not a list "
                        f"starting with a string literal; the check cannot "
                        f"tell what it runs")
                    continue
                word = string_literal(first.group(1))
            key = f"{path} {method} {word}".rstrip()
            seen.add(key)
            if key not in CTX_ACKNOWLEDGED:
                errors.append(
                    f"{line}: '{key}' is not acknowledged: a repository rule "
                    f"that downloads, extracts or runs something can bring in "
                    f"code this check does not see. Review it, then add it to "
                    f"CTX_ACKNOWLEDGED in validate-deps.py with the reason.")
    for key in sorted(set(CTX_ACKNOWLEDGED) - seen):
        errors.append(f"CTX_ACKNOWLEDGED entry '{key}' matches nothing in "
                      f"the scanned .bzl files (stale). Prune it.")
    return errors


def load_bazelrc_texts(root=REPO_ROOT):
    """{path: text} of every tracked .bazelrc file."""
    try:
        files = subprocess.run(
            ["git", "-C", root, "ls-files", ".bazelrc", "*.bazelrc"],
            capture_output=True, text=True, check=True).stdout.split()
    except (OSError, subprocess.CalledProcessError):
        files = [f for f in os.listdir(root) if f.endswith(".bazelrc")]
    texts = {}
    for rel in sorted(set(files)):
        with open(os.path.join(root, rel)) as f:
            texts[rel] = f.read()
    return texts


def check_bazelrc(texts):
    """Errors for .bazelrc flags that change where sources come from
    (BAZELRC_SOURCE_FLAGS) and are not in BAZELRC_ACKNOWLEDGED; also flags
    stale acknowledgements. `texts` is {path: text}."""
    errors, seen = [], set()
    flag_re = re.compile(r"^--(?:experimental_)?(" +
                         "|".join(BAZELRC_SOURCE_FLAGS) + r")(?:=(.*))?$")
    for path, text in sorted(texts.items()):
        # A backslash continues a line; join it so a flag cannot hide on
        # the next line (reported at the line the statement starts on).
        logical, start, buf = [], 1, ""
        for n, raw in enumerate(text.splitlines(), 1):
            if not buf:
                start = n
            if raw.rstrip().endswith("\\"):
                buf += raw.rstrip()[:-1] + " "
                continue
            logical.append((start, buf + raw))
            buf = ""
        if buf:
            logical.append((start, buf))
        for n, raw in logical:
            line = raw.split("#", 1)[0].strip()
            if not line:
                continue
            words = line.split()
            command = words[0]
            i = 1
            while i < len(words):
                m = flag_re.match(words[i])
                if m:
                    value = m.group(2)
                    if value is None and i + 1 < len(words) and \
                            not words[i + 1].startswith("--"):
                        value = words[i + 1]
                        i += 1
                    key = f"{command} --{m.group(1)}={value or ''}"
                    seen.add(key)
                    if key not in BAZELRC_ACKNOWLEDGED:
                        errors.append(
                            f"{path}:{n}: '{key}' is not acknowledged: a "
                            f"registry, repository override or vendor "
                            f"directory changes where sources come from. "
                            f"Review it, then add it to BAZELRC_ACKNOWLEDGED "
                            f"in validate-deps.py with the reason.")
                i += 1
    for key in sorted(set(BAZELRC_ACKNOWLEDGED) - seen):
        errors.append(f"BAZELRC_ACKNOWLEDGED entry '{key}' matches nothing in "
                      f"the tracked .bazelrc files (stale). Prune it.")
    return errors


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


def check_declared(decls, cpp_deps, not_bundled):
    """Every declared repository and bazel_dep is in CPP_DEPS or not_bundled.

    `decls` comes from declarations(). A repository is covered when its name
    is a CPP_DEPS entry's name or module, or its call uses the entry's version
    constant as an identifier (never a bare version string, which another
    archive could contain); each entry may be claimed by one repository only.
    A repository named after an entry must also use that entry's pin (its
    version constant, or its literal inside a url, urls, strip_prefix, tag or
    version argument), unless NAMED_WITHOUT_PIN gives the reason for that
    name, rule and file. An entry marked "bazel": False may not be declared
    as a repository at all.
    A bazel_dep is covered when the entry is named after it, resolves its
    version from it, or names it in `bazel_module`. A use_repo name must be a
    repository a scanned file declares, or be listed in not_bundled. Returns
    True if all pass.
    """
    ok = True
    keys = [(dep["name"], r"(?<![\w.\"'])" + re.escape(dep["version"]["key"])
             + r"(?![\w\"'])") for dep in cpp_deps if "key" in dep["version"]]
    module_names = {}
    for dep in cpp_deps:
        for m in (dep["name"], dep["version"].get("module"),
                  dep.get("purl_module"), dep.get("bazel_module")):
            if m:
                module_names.setdefault(m, dep["name"])
    declared_repos = {d["name"] for d in decls if d["kind"] == "repository"}
    exempted = set()
    claimed = {}
    seen = set()
    for d in decls:
        kind, name = d["kind"], d["name"]
        if kind == "use_repo" and name in declared_repos:
            continue
        # Each repository call is checked on its own: a second declaration
        # of a listed name must carry the pin as well.
        key = (kind, name, d["where"] if kind == "repository" else "")
        if key in seen:
            continue
        seen.add(key)
        hit = module_names.get(name) if kind != "use_repo" else None
        if hit is None and kind == "repository":
            body = mask(d["body"])
            hits = [dn for dn, rx in keys if re.search(rx, body)]
            hit = hits[0] if len(hits) == 1 else None
            if len(hits) > 1:
                err(f"{d['where']}: repository '{name}' uses the version "
                    f"constants of {', '.join(hits)}; the check cannot tell "
                    f"which dependency it is.")
                ok = False
                continue
        exempt = (name, d.get("rule"), d.get("path")) in NAMED_WITHOUT_PIN
        if exempt:
            exempted.add((name, d.get("rule"), d.get("path")))
        dep = next((dep for dep in cpp_deps if dep["name"] == hit), {})
        if kind != "use_repo" and hit and dep.get("bazel") is False:
            err(f"{d['where']}: {kind} '{name}' declares the CPP_DEPS "
                f"dependency '{hit}', which Bazel never fetches (it is built "
                f"outside Bazel, from its own pin); the SBOM would describe "
                f"a different source. Rename it and list it, or drop "
                f"'bazel': False from the entry if Bazel now builds it.")
            ok = False
            continue
        if kind == "repository" and hit and hit == module_names.get(name) \
                and not exempt:
            # Named after a listed dependency: it must also carry that
            # dependency's pin, or any archive could take the name.
            spec = dep["version"]
            if "key" in spec:
                carries = re.search(dict(keys)[hit], mask(d["body"]))
            elif "literal" in spec:
                carries = carries_literal(d["body"], spec["literal"])
            else:
                carries = False  # a bazel_dep module, not a repository
            if not carries:
                err(f"{d['where']}: repository '{name}' is named after the "
                    f"CPP_DEPS dependency '{hit}' but does not use its pin "
                    f"({spec.get('key') or spec.get('literal') or 'a bazel_dep module'}); "
                    f"the SBOM would describe a different source. Use the "
                    f"dependency's version constant, or rename it and list it.")
                ok = False
                continue
        if kind == "repository" and hit:
            other = claimed.setdefault(hit, name)
            if other != name:
                err(f"{d['where']}: repository '{name}' and repository "
                    f"'{other}' both claim the CPP_DEPS dependency '{hit}' "
                    f"(its name or version constant); one of them is not in "
                    f"the SBOM. Give it its own CPP_DEPS entry or list it as "
                    f"not bundled.")
                ok = False
                continue
        reason = not_bundled.get(name)
        label = {"bazel_dep": "bazel_dep", "repository": "repository",
                 "use_repo": "extension repository"}[kind]
        if hit and reason is not None:
            err(f"cpe-map.yaml not_bundled lists {label} '{name}', but it "
                f"is the CPP_DEPS dependency '{hit}'. Drop the "
                f"not_bundled entry.")
            ok = False
        elif hit:
            continue
        elif reason is None:
            what = ("is not declared by any scanned MODULE.bazel or .bzl file "
                    "(an extension this check does not parse provides it) and "
                    "is not" if kind == "use_repo" else "is neither a C/C++ "
                    "dependency in generate-sbom.py CPP_DEPS (so it is not in "
                    "the SBOM or the CVE scan) nor")
            err(f"{d['where']} declares {label} '{name}', which {what} "
                f"listed in cpe-map.yaml not_bundled: with a reason. Add it to "
                f"CPP_DEPS and cpe-map.yaml, or list it as not bundled.")
            ok = False
        elif not reason.strip():
            err(f"cpe-map.yaml not_bundled entry '{name}' has no reason.")
            ok = False
    for key in sorted(set(NAMED_WITHOUT_PIN) - exempted):
        err(f"NAMED_WITHOUT_PIN entry {key} matches no repository call "
            f"(stale). Prune it.")
        ok = False
    names = {d["name"] for d in decls}
    for name in sorted(set(not_bundled) - names):
        err(f"cpe-map.yaml not_bundled entry '{name}' matches no repository "
            f"or bazel_dep declared in MODULE.bazel or a .bzl file (stale). "
            f"Prune it.")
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


def check_removals_file(path=REMOVALS_PATH):
    """The reviewed snapshot-removals file reads and every row is well-formed
    (the same reader the pull-request snapshot check uses). Returns True if
    it passes."""
    try:
        _, errors = check_snapshot_refresh.load_removals(path)
    except (OSError, ValueError) as e:
        errors = [f"{path}: {e}"]
    for e in errors:
        err(e)
    return not errors


def check_osv_ignores(osv_ignores, pins, cpe_map, snapshot_path):
    """Validate every osv-ignore.yaml entry against the pins and the snapshot.

    Each entry must name a dep with an `osv_git`, hold for the current pin
    (pinned_version), and still suppress a record in the snapshot.
    Returns True if all entries pass.
    """
    ok = True
    candidates = {}
    for (oid, dep), entry in sorted(osv_ignores.items()):
        pin = pins.get(dep)
        if pin is None or not (cpe_map.get(dep) or {}).get("osv_git"):
            err(f"osv-ignore.yaml: {oid} names dep '{dep}', which is not an "
                f"annotated C/C++ dep with an osv_git, so the entry can never "
                f"suppress a record. Fix the dep name or prune the entry.")
            ok = False
            continue
        if entry.get("pinned_version") != pin:
            err(f"osv-ignore.yaml: {oid} ({dep}) is INCONSISTENT: it holds "
                f"only for pinned_version {entry.get('pinned_version')}, but "
                f"the pin is now {pin}, so the entry is not applied. "
                f"Re-triage the record at the new pin and update or prune "
                f"the entry.")
            ok = False
            continue
        candidates[(oid, dep)] = entry
    if not candidates:
        return ok
    try:
        cpes, feeds = load_snapshot_doc(snapshot_path)
        osv = load_snapshot_osv(snapshot_path)
    except Exception as exc:  # noqa: BLE001
        err(f"cannot load snapshot {snapshot_path} to check osv-ignore.yaml "
            f"entries for staleness: {exc}")
        return False
    results, _ = scan(deps_subset={d for _, d in candidates}, snapshot=cpes,
                      snapshot_feeds=feeds, snapshot_osv=osv)
    used = {(oid, r["dep"]) for r in results
            for oid in r.get("osv_ignores_used", [])}
    errors = {r["dep"]: r["error"] for r in results if r.get("error")}
    snap_rel = os.path.relpath(snapshot_path, REPO_ROOT)
    for (oid, dep) in sorted(candidates):
        if dep in errors:
            err(f"osv-ignore.yaml: {oid} ({dep}): cannot check for "
                f"staleness, the snapshot scan could not evaluate {dep}: "
                f"{errors[dep]}")
            ok = False
        elif (oid, dep) not in used:
            err(f"osv-ignore.yaml: {oid} ({dep}) is STALE: it suppresses no "
                f"record against {snap_rel}: OSV no longer lists it for "
                f"{dep}'s pinned commit, NVD lists it under one of its "
                f"aliases (so cve-ignore.yaml governs it), it is below the "
                f"severity floor, or the upstream feed retires it. Prune it.")
            ok = False
    return ok


def check_cpe_aliases(name, meta):
    """cpe_aliases, when present, lists further well-formed CPE names of a dep
    with a real cpe: each one is queried by cve_scan.py, kept in the snapshot
    and carried in the SBOM. Returns True if it passes."""
    raw = meta.get("cpe_aliases")
    if raw is None:
        return True
    cpe = meta.get("cpe")
    aliases = [a for a in re.split(r"[,\s]+", raw) if a]
    if not aliases:
        err(f"dependency '{name}' has an empty cpe_aliases; drop it or list "
            f"the further `cpe:2.3:a:vendor:product` names.")
        return False
    if not cpe or cpe == "N/A":
        err(f"dependency '{name}' has cpe_aliases without a real cpe; put the "
            f"main name in cpe.")
        return False
    ok = True
    for alias in aliases:
        if not CPE_RE.match(alias):
            err(f"dependency '{name}' has malformed cpe_aliases entry "
                f"{alias!r} — expected `cpe:2.3:a:vendor:product`.")
            ok = False
        elif alias == cpe or aliases.count(alias) > 1:
            err(f"dependency '{name}' lists {alias} twice in cpe and "
                f"cpe_aliases.")
            ok = False
    return ok


def check_identities(cpp_deps, cpe_map):
    """Every dep has a CPE, a GitHub repository (OSV GIT) or an exemption.

    An identity check only; that a dep is scanned (osv_git for a dep with
    cpe "N/A") is checked in main().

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
    pins = dict(load_cpp_deps())
    repos = {d["name"]: d.get("repo") for d in _gen.CPP_DEPS}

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
        if not check_cpe_aliases(name, meta):
            ok = False

        osv_git = meta.get("osv_git")
        osv_none = meta.get("osv_none")
        if osv_git is not None:
            repo = repos.get(name)
            if repo and osv_git.rstrip("/").lower() != \
                    f"https://github.com/{repo}".lower():
                err(f"dependency '{name}' has osv_git {osv_git!r}, but "
                    f"generate-sbom.py CPP_DEPS names its repository "
                    f"{repo!r}: the SBOM and the OSV query must name the same "
                    f"source. Use https://github.com/{repo}.")
                ok = False
            if not osv_git.startswith("https://"):
                err(f"dependency '{name}' has osv_git {osv_git!r}: expected "
                    f"the https:// URL of the upstream git repository.")
                ok = False
            if osv_ref_for(meta, pins[name]) is None:
                err(f"dependency '{name}': cannot form a git ref for pin "
                    f"{pins[name]!r} from osv_ref {meta.get('osv_ref')!r}. "
                    f"Set osv_ref to the tag template, or omit it when the "
                    f"pin is a full commit.")
                ok = False
            if osv_none is not None:
                err(f"dependency '{name}' has both osv_git and osv_none.")
                ok = False
        elif cpe == "N/A":
            err(f"dependency '{name}' has cpe: \"N/A\" and no osv_git, so "
                f"nothing scans it. Add osv_git (and osv_ref).")
            ok = False
        elif not osv_none:
            err(f"dependency '{name}' has neither osv_git nor osv_none: name "
                f"its upstream git repository (osv_git, osv_ref) so OSV is "
                f"queried for the pinned commit, or say why it cannot be "
                f"(osv_none).")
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
    texts = load_build_texts()
    decls, parse_errors = declarations(texts)
    for e in parse_errors:
        err(f"cannot read a dependency declaration: {e}")
        ok = False
    not_bundled = load_not_bundled()
    if not check_declared(decls, _gen.CPP_DEPS, not_bundled):
        ok = False

    # 1e. Nothing else changes where sources come from: an override fetches
    #     a listed dependency's pin, a repository rule downloads or runs
    #     nothing unacknowledged, and every .bazelrc registry, repository
    #     override and vendor directory is acknowledged.
    rc_texts = load_bazelrc_texts()
    for e in (check_override_sources(texts.get("MODULE.bazel", ""),
                                     _gen.CPP_DEPS, pins)
              + check_ctx_fetches(texts) + check_bazelrc(rc_texts)):
        err(f"dependency source: {e}")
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
    if not check_ignores(ignores, pins, cpe_map, args.snapshot):
        ok = False

    # 4. The same for osv-ignore.yaml (pin-exact, and not stale).
    osv_ignores = load_osv_ignores()
    if not check_osv_ignores(osv_ignores, pins, cpe_map, args.snapshot):
        ok = False

    # 5. The reviewed snapshot-removals file is well-formed.
    if not check_removals_file():
        ok = False

    if ok:
        real = sum(1 for n in cpp_deps if cpe_map[n].get("cpe") not in (None, "N/A"))
        na = len(cpp_deps) - real
        osv = sum(1 for n in cpp_deps if cpe_map[n].get("osv_git"))
        exempt = sum(1 for n in cpp_deps if cpe_map[n].get("scan_exempt"))
        print(f"OK: all {len(cpp_deps)} vendored C/C++ deps annotated "
              f"({real} with CPE, {na} N/A + justification; {osv} queried in "
              f"OSV by commit; {exempt} scan_exempt); "
              f"{len({d['name'] for d in decls})} declarations in "
              f"{len(texts)} MODULE.bazel/.bzl files listed or not bundled "
              f"({len(not_bundled)} not bundled); "
              f"{len(ignores)} cve-ignore.yaml entr"
              f"{'y' if len(ignores) == 1 else 'ies'} and "
              f"{len(osv_ignores)} osv-ignore.yaml entr"
              f"{'y' if len(osv_ignores) == 1 else 'ies'} consistent and live.")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
