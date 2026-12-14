#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

"""Validate OpenVEX statement files used by the release security gates.

Walks the given directory for ``*.vex.json`` files. For each file:
  * Must be valid JSON.
  * Must declare an OpenVEX ``@context`` (a URI containing ``openvex.dev``).
  * Must carry document-level ``author`` and ``timestamp`` (RFC 3339).
  * Must contain a non-null ``statements`` array.
  * Each statement must carry ``vulnerability`` (with a name), ``products``,
    ``status``, and ``status`` must be one of the four values OpenVEX 0.2
    defines: ``not_affected``, ``affected``, ``fixed``,
    ``under_investigation``.
  * ``not_affected`` statements must carry a ``justification`` from the
    OpenVEX 0.2 enum or an ``impact_statement``: a bare not_affected is an
    unsupported claim, not an assessment. A ``justification`` outside the
    enum fails.
  * ``affected`` statements must carry an ``action_statement``.
  * Every product must name a version: its ``@id`` is a purl with a
    non-empty ``@version``. A product without a version names no exact
    package, and a VEX consumer that reads it as every version would keep
    suppressing the finding after a bump.
  * A ``not_affected`` statement whose ``impact_statement`` carries an
    ``Expires: YYYY-MM-DD`` marker is time-boxed: once that date is in the
    past the file fails validation, so a suppression nobody re-evaluates
    reddens the scan instead of silently outliving its evidence. OpenVEX
    has no expiry field, which is why the marker lives in the free-text
    impact statement; the marker is optional, and a statement without one
    is open-ended (as every pre-existing statement was).
  * When an SPDX SBOM with the same stem sits next to the VEX file
    (``x.spdx.json`` for ``x.vex.json``), every product naming one of its
    packages must be exactly that package's purl (compared as
    tools/ci/apply-vex.py compares: no qualifiers or subpath, type,
    namespace and name case-folded). grype reports the SBOM purl for the
    package and apply-vex matches on it, so a statement naming any other
    purl or version silently suppresses nothing. A product names a package
    when its purl name is the package name. Products the SBOM does not list
    (lockfile packages, for example) are not checked.

Exit 0 if the directory contains no VEX file (the Pool guards job
documents that this is allowed and grype will run without suppressions).

Exit 1 on any structural problem; prints a GitHub-Actions ``::error file=``
annotation pointing at the offending file.

The rules are a superset of pagespeed-optimizer's tools/ci/validate-vex.py,
which is to take this file byte for byte; until then the two copies differ.

Usage:
    tools/ci/validate-vex.py sbom/
    tools/ci/validate-vex.py --self-test
"""

import contextlib
import datetime
import io
import json
import os
import re
import sys
import tempfile
import urllib.parse

OPENVEX_STATUSES = {"not_affected", "affected", "fixed", "under_investigation"}

# OpenVEX 0.2 justification label enum (required for not_affected unless an
# impact_statement is given).
OPENVEX_JUSTIFICATIONS = {
    "component_not_present",
    "vulnerable_code_not_present",
    "vulnerable_code_not_in_execute_path",
    "vulnerable_code_cannot_be_controlled_by_adversary",
    "inline_mitigations_already_exist",
}

# RFC 3339 date-time, e.g. 2026-06-11T12:00:00Z or with offset/fraction.
# RFC 3339 permits lowercase t/z separators.
TIMESTAMP_RE = re.compile(
    r"^\d{4}-\d{2}-\d{2}[Tt]\d{2}:\d{2}:\d{2}(\.\d+)?([Zz]|[+-]\d{2}:\d{2})$"
)

# Time-box marker inside a not_affected impact_statement, e.g.
# "Expires: 2026-12-02. Surface: ...". Word-bounded so prose such as
# "expires" elsewhere in the statement cannot accidentally arm it.
EXPIRES_RE = re.compile(r"\bExpires:\s*(\d{4}-\d{2}-\d{2})\b")


def fail(path: str, msg: str) -> None:
    print(f"::error file={path}::{msg}", file=sys.stderr)


def expiry_of(stmt: dict) -> "datetime.date | None":
    """Return the statement's Expires date, or None when it has no marker.

    Raises ValueError on a marker that matches the shape but is not a real
    calendar date (e.g. 2026-13-45).
    """
    text = stmt.get("impact_statement")
    if not isinstance(text, str):
        return None
    m = EXPIRES_RE.search(text)
    if not m:
        return None
    return datetime.date.fromisoformat(m.group(1))


def product_has_version(pid) -> bool:
    """True for a purl ``pkg:type/[ns/]name@version`` with a non-empty version."""
    if not isinstance(pid, str) or not pid.startswith("pkg:"):
        return False
    body = re.split(r"[?#]", pid, maxsplit=1)[0]
    name, sep, version = body.rpartition("@")
    return bool(sep and version and "/" in name)


def purl_name(pid):
    """pkg:TYPE[/NAMESPACE]/NAME@VERSION -> lowercased, decoded NAME."""
    body = re.split(r"[?#]", str(pid), maxsplit=1)[0]
    body = re.sub(r"^pkg:", "", body)
    path = body.rpartition("@")[0] if "@" in body.split("/", 1)[-1] else body
    return urllib.parse.unquote(path).rstrip("/").split("/")[-1].lower()


def normalize_purl(purl):
    """The comparable form of a purl, as tools/ci/apply-vex.py compares it:
    qualifiers and subpath dropped, percent-encoding decoded, the type,
    namespace and name case-folded, the version kept. None for a non-purl."""
    if not isinstance(purl, str) or not purl.startswith("pkg:"):
        return None
    body = re.split(r"[?#]", purl, maxsplit=1)[0]
    path, sep, version = body.rpartition("@")
    if not sep or "/" not in path:
        path, version = body, ""
    path = urllib.parse.unquote(path).lower().rstrip("/")
    return f"{path}@{urllib.parse.unquote(version)}" if version else path


def sbom_purls(path):
    """{lowercased package name: {purl, ...}} of an SPDX JSON SBOM (every
    PACKAGE-MANAGER purl of each package, as written)."""
    with open(path) as f:
        doc = json.load(f)
    out = {}
    for pkg in doc.get("packages", []):
        name = (pkg.get("name") or "").lower()
        purls = out.setdefault(name, set()) if name else set()
        for ref in pkg.get("externalRefs") or []:
            if ref.get("referenceType") == "purl" and ref.get("referenceLocator"):
                purls.add(ref["referenceLocator"])
    return out


def check_products_against_sbom(path, statements, sbom_path):
    """Every product naming an SBOM package is exactly one of its purls."""
    try:
        purls = sbom_purls(sbom_path)
    except (OSError, ValueError) as exc:
        fail(path, f"Cannot read the SBOM {sbom_path}: {exc}")
        return False
    ok = True
    for i, stmt in enumerate(statements):
        for prod in stmt.get("products") or []:
            pid = prod.get("@id") if isinstance(prod, dict) else prod
            name = purl_name(pid)
            if name not in purls:
                continue
            want = purls[name]
            if normalize_purl(pid) not in {normalize_purl(p) for p in want}:
                shown = ", ".join(sorted(want)) or "no purl"
                fail(path, f"statements[{i}] product '{pid}' names the SBOM "
                     f"package {name}, but {os.path.basename(sbom_path)} gives "
                     f"it {shown}: grype reports that purl and apply-vex "
                     f"matches on it, so this statement suppresses nothing. "
                     f"Use exactly {sorted(want)[0] if want else 'the package purl'}.")
                ok = False
    return ok


def validate(path: str, today: "datetime.date | None" = None) -> bool:
    """Return True if `path` is a structurally valid OpenVEX document.

    `today` is injectable for tests; it defaults to the current UTC date.
    """
    if today is None:
        today = datetime.datetime.now(datetime.timezone.utc).date()
    try:
        with open(path) as f:
            doc = json.load(f)
    except json.JSONDecodeError as exc:
        fail(path, f"Not valid JSON: {exc}")
        return False
    except OSError as exc:
        fail(path, f"Cannot read file: {exc}")
        return False

    ctx = doc.get("@context", "")
    if not isinstance(ctx, str) or "openvex.dev" not in ctx:
        fail(path, "Missing OpenVEX @context (https://openvex.dev/ns/...)")
        return False

    author = doc.get("author")
    if not isinstance(author, str) or not author.strip():
        fail(path, "Missing document-level 'author'")
        return False

    timestamp = doc.get("timestamp")
    if not isinstance(timestamp, str) or not TIMESTAMP_RE.match(timestamp):
        fail(
            path,
            "Missing or malformed document-level 'timestamp' "
            "(expected RFC 3339, e.g. 2026-06-11T12:00:00Z)",
        )
        return False

    statements = doc.get("statements")
    if not isinstance(statements, list):
        fail(path, "Missing or non-array .statements")
        return False

    for i, stmt in enumerate(statements):
        if not isinstance(stmt, dict):
            fail(path, f"statements[{i}] is not an object")
            return False
        for required in ("vulnerability", "products", "status"):
            if required not in stmt:
                fail(path, f"statements[{i}] missing required field '{required}'")
                return False
        vuln = stmt["vulnerability"]
        vuln_name = vuln.get("name") if isinstance(vuln, dict) else vuln
        if not isinstance(vuln_name, str) or not vuln_name.strip():
            fail(path, f"statements[{i}].vulnerability has no name — matches nothing")
            return False
        products = stmt["products"]
        if not isinstance(products, list) or not products:
            fail(path, f"statements[{i}].products must be a non-empty array")
            return False
        # Every status, `fixed` included: apply-vex.py suppresses findings
        # for both `not_affected` and `fixed`, so both must stop applying
        # when the package moves.
        for prod in products:
            pid = prod.get("@id") if isinstance(prod, dict) else prod
            if not product_has_version(pid):
                fail(
                    path,
                    f"statements[{i}] product {pid!r} names no version: use a "
                    "purl with @<version> equal to the version the scanned "
                    "SBOM or lockfile reports, so the statement stops "
                    "applying when the package moves",
                )
                return False
        status = stmt["status"]
        if status not in OPENVEX_STATUSES:
            fail(
                path,
                f"statements[{i}].status='{status}' not one of "
                f"{sorted(OPENVEX_STATUSES)}",
            )
            return False
        if status == "affected" and not stmt.get("action_statement"):
            fail(path, f"statements[{i}] is affected without an 'action_statement'")
            return False
        if status == "not_affected":
            justification = stmt.get("justification")
            if justification is None and not stmt.get("impact_statement"):
                fail(
                    path,
                    f"statements[{i}] is not_affected without a "
                    "'justification' or 'impact_statement' — an unsupported "
                    "claim, not an assessment",
                )
                return False
            if justification is not None and (
                    justification not in OPENVEX_JUSTIFICATIONS):
                fail(
                    path,
                    f"statements[{i}].justification='{justification}' not one "
                    f"of {sorted(OPENVEX_JUSTIFICATIONS)}",
                )
                return False
            try:
                expires = expiry_of(stmt)
            except ValueError:
                fail(
                    path,
                    f"statements[{i}] ({vuln_name}) has a malformed "
                    "'Expires: YYYY-MM-DD' marker in impact_statement",
                )
                return False
            if expires is not None and expires < today:
                fail(
                    path,
                    f"statements[{i}] ({vuln_name}) suppression expired on "
                    f"{expires.isoformat()} — re-evaluate the finding and "
                    "either bump the dependency or renew the statement with "
                    "a new 'Expires: YYYY-MM-DD' and refreshed evidence",
                )
                return False

    if path.endswith(".vex.json"):
        sbom_path = path[: -len(".vex.json")] + ".spdx.json"
        if os.path.exists(sbom_path) and not check_products_against_sbom(
                path, statements, sbom_path):
            return False

    print(f"OK: {path} ({len(statements)} statement(s))")
    return True


def _vex_doc(impact_statement, status="not_affected",
             product="pkg:npm/example@1.0.0"):
    return {
        "@context": "https://openvex.dev/ns/v0.2.0",
        "author": "self-test",
        "timestamp": "2026-01-01T00:00:00Z",
        "statements": [
            {
                "vulnerability": {"name": "GHSA-test-0000-0000"},
                "products": [{"@id": product}],
                "status": status,
                "justification": "vulnerable_code_not_in_execute_path",
                "impact_statement": impact_statement,
            }
        ],
    }


_SBOM = {"packages": [
    {"name": "pcre2", "versionInfo": "10.49", "externalRefs": [
        {"referenceType": "purl",
         "referenceLocator": "pkg:github/PCRE2Project/pcre2@pcre2-10.49"}]},
    {"name": "aom", "versionInfo": "3b624af45b86646a20b11a9ff803aeae588cdee6",
     "externalRefs": [{"referenceType": "purl",
                       "referenceLocator": "pkg:generic/aom@v3.12.0"}]},
    {"name": "giflib", "versionInfo": "5.2.2"},  # no purl
    {"name": "schema", "versionInfo": "3.21.11", "externalRefs": [
        {"referenceType": "purl",
         "referenceLocator": "pkg:npm/%40nuxt/schema@3.21.11"}]},
]}


def _edit(doc, **fields):
    """`doc` with document-level author/timestamp or statement fields set
    (None removes the field)."""
    for key, value in fields.items():
        target = doc if key in ("author", "timestamp") else doc["statements"][0]
        if value is None:
            target.pop(key, None)
        else:
            target[key] = value
    return doc


def self_test() -> int:
    """Fixture suite for the Expires time-box: expired/malformed fail, the
    rest pass. `today` is pinned so the cases never rot."""
    today = datetime.date(2026, 10, 3)
    cases = [
        # (name, document, expected validate() result)
        ("no marker is open-ended", _vex_doc("Not reachable. Re-evaluate on bump."), True),
        ("future marker passes", _vex_doc("Expires: 2026-12-02. Surface: x."), True),
        ("marker on today passes", _vex_doc("Expires: 2026-10-03. Surface: x."), True),
        ("marker yesterday fails", _vex_doc("Expires: 2026-10-02. Surface: x."), False),
        ("malformed marker date fails", _vex_doc("Expires: 2026-13-45. Surface: x."), False),
        ("marker anywhere in prose", _vex_doc("Dev-only. Expires: 2025-01-01 (renew)."), False),
        ("lowercase prose does not arm", _vex_doc("the token expires: 2025-01-01 server side"), True),
        ("marker ignored on non-not_affected", _vex_doc("Expires: 2025-01-01.", status="fixed"), True),
        ("absent impact_statement is fine", _vex_doc(None), True),
        ("bad status still fails", _vex_doc("x", status="maybe"), False),
        ("missing author fails", _edit(_vex_doc("x"), author=None), False),
        ("blank author fails", _edit(_vex_doc("x"), author=" "), False),
        ("malformed timestamp fails",
         _edit(_vex_doc("x"), timestamp="2026-01-01"), False),
        ("offset timestamp passes",
         _edit(_vex_doc("x"), timestamp="2026-01-01t10:00:00.5+02:00"), True),
        ("unnamed vulnerability fails",
         _edit(_vex_doc("x"), vulnerability={"name": " "}), False),
        ("justification outside the enum fails",
         _edit(_vex_doc("x"), justification="trust me"), False),
        ("not_affected with neither justification nor impact fails",
         _edit(_vex_doc(None), justification=None), False),
        ("not_affected with only an impact_statement passes",
         _edit(_vex_doc("Not reachable."), justification=None), True),
        ("affected without an action_statement fails",
         _vex_doc("x", status="affected"), False),
        ("affected with an action_statement passes",
         _edit(_vex_doc("x", status="affected"), action_statement="Update."),
         True),
        ("unversioned purl fails", _vex_doc("x", product="pkg:generic/aom"), False),
        ("empty version fails", _vex_doc("x", product="pkg:npm/example@"), False),
        ("scoped npm without version fails", _vex_doc("x", product="pkg:npm/%40nuxt/schema"), False),
        ("non-purl product fails", _vex_doc("x", product="example"), False),
        ("scoped npm with version passes", _vex_doc("x", product="pkg:npm/%40nuxt/schema@3.21.11"), True),
        ("qualifiers after the version pass", _vex_doc("x", product="pkg:generic/aom@3b624af?vcs_url=x"), True),
        # Products against a sibling SBOM: a product naming an SBOM package
        # must be exactly that package's purl (what grype reports and
        # apply-vex matches), not its versionInfo or another form.
        ("product equal to the SBOM purl passes",
         _vex_doc("x", product="pkg:github/PCRE2Project/pcre2@pcre2-10.49"),
         True, _SBOM),
        ("product with case and qualifiers of the SBOM purl passes",
         _vex_doc("x", product="pkg:github/pcre2project/pcre2@pcre2-10.49?x=y"),
         True, _SBOM),
        ("product at the SBOM versionInfo fails",
         _vex_doc("x", product="pkg:github/PCRE2Project/pcre2@10.49"), False,
         _SBOM),
        ("product of another purl type fails",
         _vex_doc("x", product="pkg:generic/pcre2@pcre2-10.49"), False, _SBOM),
        ("generic product at the SBOM purl passes",
         _vex_doc("x", product="pkg:generic/aom@v3.12.0"), True, _SBOM),
        ("generic product at the commit versionInfo fails",
         _vex_doc("x", product="pkg:generic/aom@3b624af45b86646a20b11a9ff803aeae588cdee6"),
         False, _SBOM),
        ("product for an SBOM package with no purl fails",
         _vex_doc("x", product="pkg:generic/giflib@5.2.2"), False, _SBOM),
        ("encoded npm scope matches the SBOM purl",
         _vex_doc("x", product="pkg:npm/@nuxt/schema@3.21.11"), True, _SBOM),
        ("npm product at another version fails",
         _vex_doc("x", product="pkg:npm/%40nuxt/schema@3.21.12"), False, _SBOM),
        ("product the SBOM does not list is not checked",
         _vex_doc("x", product="pkg:npm/example@1.0.0"), True, _SBOM),
        # `fixed` suppresses a finding in apply-vex.py just like
        # `not_affected`, so its products are held to the same two checks:
        # a version, and exactly the SBOM purl for a package the SBOM lists.
        ("fixed at the SBOM purl passes",
         _vex_doc("x", status="fixed",
                  product="pkg:github/PCRE2Project/pcre2@pcre2-10.49"), True,
         _SBOM),
        ("fixed at the SBOM versionInfo fails",
         _vex_doc("x", status="fixed",
                  product="pkg:github/PCRE2Project/pcre2@10.49"), False, _SBOM),
        ("fixed without a version fails",
         _vex_doc("x", status="fixed", product="pkg:generic/aom"), False,
         _SBOM),
        # A package the SBOM does not list: only the version check sees it.
        ("fixed without a version, not in the SBOM, fails",
         _vex_doc("x", status="fixed", product="pkg:npm/example"), False,
         _SBOM),
        ("fixed at another version fails",
         _vex_doc("x", status="fixed", product="pkg:generic/aom@v3.11.0"),
         False, _SBOM),
        ("fixed at the commit versionInfo fails",
         _vex_doc("x", status="fixed",
                  product="pkg:generic/aom@3b624af45b86646a20b11a9ff803aeae588cdee6"),
         False, _SBOM),
    ]
    failed = []
    with tempfile.TemporaryDirectory() as d:
        for n, (name, doc, want, *sbom) in enumerate(cases):
            path = os.path.join(d, f"case{n}.vex.json")
            with open(path, "w") as f:
                json.dump(doc, f)
            if sbom:
                with open(os.path.join(d, f"case{n}.spdx.json"), "w") as f:
                    json.dump(sbom[0], f)
            # Swallow the per-case output: the expected-failure cases emit
            # `::error file=` lines, which GitHub Actions would otherwise turn
            # into annotations on a PASSING step.
            sink = io.StringIO()
            with contextlib.redirect_stdout(sink), contextlib.redirect_stderr(sink):
                got = validate(path, today=today)
            if got != want:
                failed.append(f"{name}: want {want}, got {got}\n{sink.getvalue()}")
    if failed:
        for line in failed:
            print(f"FAIL: {line}", file=sys.stderr)
        print(f"FAIL: {len(failed)} of {len(cases)} self-test cases", file=sys.stderr)
        return 1
    print(f"OK: all {len(cases)} self-test cases behave as specified.")
    return 0


def main() -> int:
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        return self_test()
    if len(sys.argv) != 2:
        print("usage: validate-vex.py <dir> | --self-test", file=sys.stderr)
        return 2

    sbom_dir = sys.argv[1]
    if not os.path.isdir(sbom_dir):
        print(f"::error::Not a directory: {sbom_dir}", file=sys.stderr)
        return 2

    vex_files = sorted(
        os.path.join(sbom_dir, name)
        for name in os.listdir(sbom_dir)
        if name.endswith(".vex.json")
    )
    if not vex_files:
        print(f"No VEX file found in {sbom_dir} — nothing to validate.")
        return 0

    ok = True
    for path in vex_files:
        if not validate(path):
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
