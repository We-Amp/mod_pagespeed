#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Reusable-workflow permission-widening gate (BLOCKING, PR CI).

    check_reusable_permissions.py [--repo OWNER/REPO] [tree-root]
    check_reusable_permissions.py --self-test

GitHub validates EVERY job of a called workflow against the permissions of
the caller job at startup, whatever that job's `if:` says. A called job that
asks for more than the caller grants fails the whole run with
`startup_failure` ("The nested job 'X' is requesting 'actions: write', but is
only allowed 'actions: read'."). Nothing else lints for this.

For every job with a `uses:` that names a reusable workflow of THIS
repository (`./.github/workflows/X.yml`, or `OWNER/REPO/.github/workflows/
X.yml@ref`, read from the working tree), the gate computes the caller job's
effective permissions and checks every job of X against them, `if:` ignored,
recursing into nested reusable calls (a nested caller's ceiling is its own
effective permissions).

Effective permissions of a job: its own `permissions:`, else the workflow's
top-level `permissions:`, else (callee jobs only) the caller's ceiling, which
can never widen. A CALLER job with no permissions at all (neither its own nor
the workflow's) gets the repository default, which depends on a repository
setting the gate cannot see: that caller is skipped, with a note. Levels
order none < read < write; `read-all`, `write-all` and `{}` are understood;
a scope missing from an explicit map counts as none. Calls into other
repositories are skipped with a note.

The repository slug comes from --repo, else $GITHUB_REPOSITORY, else the
`origin` remote of the tree; without one only `./` calls are checked.

Standard library only (no YAML parser): workflow files are read by
indentation, which is enough for the keys used here. Run it with
`python3 -I`. Exits 1 and prints one line per violation.
"""

import glob
import os
import re
import subprocess
import sys
import tempfile

SCOPES = (
    "actions", "attestations", "checks", "contents", "deployments",
    "discussions", "id-token", "issues", "models", "packages", "pages",
    "pull-requests", "security-events", "statuses",
)
LEVEL = {"none": 0, "read": 1, "write": 2}
NAME = {0: "none", 1: "read", 2: "write"}


# ---------------------------------------------------------------- YAML subset
def _strip_comment(s):
    out, q = [], None
    for i, c in enumerate(s):
        if q:
            if c == q:
                q = None
        elif c in "'\"" and (i == 0 or s[i - 1] in " \t:[{,"):
            q = c
        elif c == "#" and (i == 0 or s[i - 1] in " \t"):
            break
        out.append(c)
    return "".join(out).rstrip()


def _unquote(v):
    v = v.strip()
    if len(v) >= 2 and v[0] == v[-1] and v[0] in "'\"":
        return v[1:-1]
    return v


def _flow(v):
    """`{}` / `{a: b, c: d}` -> dict, else the unquoted scalar."""
    v = v.strip()
    if v.startswith("{") and v.endswith("}"):
        d = {}
        for part in v[1:-1].split(","):
            if ":" in part:
                k, _, x = part.partition(":")
                d[_unquote(k)] = _unquote(x)
        return d
    return _unquote(v)


def parse(text):
    """Nested dicts of the block mappings in `text`. Sequences and block
    scalars are skipped whole; flow maps become dicts."""
    root = {}
    stack = [(-1, root)]  # (indent, mapping)
    skip_gt = None        # skip lines indented deeper than this
    for raw in text.splitlines():
        if not raw.strip():
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if skip_gt is not None:
            if indent > skip_gt:
                continue
            skip_gt = None
        line = _strip_comment(raw)
        body = line.strip()
        if not body or body in ("---", "...") or body.startswith("%"):
            continue
        if body.startswith("- ") or body == "-":
            skip_gt = indent
            continue
        m = re.match(r"""^("[^"]*"|'[^']*'|[^\s:'"][^:]*?)\s*:(?:\s+(.*))?$""", body)
        if not m:
            continue
        key = _unquote(m.group(1))
        val = (m.group(2) or "").strip()
        while stack and stack[-1][0] >= indent:
            stack.pop()
        cur = stack[-1][1]
        if val == "":
            child = {}
            cur[key] = child
            stack.append((indent, child))
        elif re.match(r"^[|>][+-]?\d*$", val):
            cur[key] = ""
            skip_gt = indent
        else:
            cur[key] = _flow(val)
    return root


# ---------------------------------------------------------------- permissions
def perm_map(v):
    """A parsed `permissions:` value -> {scope: level}, or None when absent."""
    if v is None:
        return None
    if isinstance(v, str):
        if v == "read-all":
            return {s: 1 for s in SCOPES}
        if v == "write-all":
            return {s: 2 for s in SCOPES}
        return {}
    if isinstance(v, dict):
        return {k: LEVEL.get(str(x), 0) for k, x in v.items()}
    return {}


def level(pm, scope):
    return pm.get(scope, 0)


# ---------------------------------------------------------------- the check
class Checker:
    def __init__(self, root, repo):
        self.root = root
        self.repo = (repo or "").lower()
        self.cache = {}
        self.problems = []
        self.notes = []

    def load(self, rel):
        if rel not in self.cache:
            path = os.path.join(self.root, rel)
            try:
                with open(path, encoding="utf-8") as f:
                    self.cache[rel] = parse(f.read())
            except OSError:
                self.cache[rel] = None
        return self.cache[rel]

    def resolve(self, uses):
        """-> (relpath, None) for this repo, (None, note) to skip."""
        uses = uses.strip()
        if uses.startswith("./"):
            return uses[2:].split("@")[0], None
        m = re.match(r"^([^/\s]+)/([^/\s]+)/(\.github/workflows/[^@\s]+)(?:@\S+)?$", uses)
        if not m:
            return None, "not a reusable workflow reference"
        slug = ("%s/%s" % (m.group(1), m.group(2))).lower()
        if self.repo and slug == self.repo:
            return m.group(3), None
        return None, "calls another repository (%s), skipped" % slug

    def check_call(self, where, uses, ceiling, chain):
        rel, note = self.resolve(uses)
        if rel is None:
            self.notes.append("%s: uses %s: %s" % (where, uses, note))
            return
        if rel in chain:
            self.notes.append("%s: recursive call of %s, skipped" % (where, rel))
            return
        wf = self.load(rel)
        if wf is None:
            self.problems.append("%s: called file %s not found in the tree" % (where, rel))
            return
        top = perm_map(wf.get("permissions"))
        jobs = wf.get("jobs") or {}
        for jid, job in jobs.items():
            if not isinstance(job, dict):
                continue
            jp = perm_map(job.get("permissions"))
            eff = jp if jp is not None else (top if top is not None else None)
            callee = "%s:%s" % (rel, jid)
            if eff is not None:
                for scope in sorted(set(eff) | set(ceiling)):
                    asked, allowed = level(eff, scope), level(ceiling, scope)
                    if asked > allowed:
                        self.problems.append(
                            "%s -> %s: %s: asked %s, allowed %s"
                            % (where, callee, scope, NAME[asked], NAME[allowed]))
            else:
                eff = ceiling  # inherits, never widens
            nested = job.get("uses")
            if isinstance(nested, str):
                self.check_call(callee, nested, eff, chain | {rel})

    def run(self):
        files = sorted(glob.glob(os.path.join(self.root, ".github", "workflows", "*.yml"))
                       + glob.glob(os.path.join(self.root, ".github", "workflows", "*.yaml")))
        for path in files:
            rel = os.path.relpath(path, self.root).replace(os.sep, "/")
            wf = self.load(rel)
            if not wf:
                continue
            top = perm_map(wf.get("permissions"))
            for jid, job in (wf.get("jobs") or {}).items():
                if not isinstance(job, dict) or not isinstance(job.get("uses"), str):
                    continue
                where = "%s:%s" % (rel, jid)
                jp = perm_map(job.get("permissions"))
                ceiling = jp if jp is not None else top
                if ceiling is None:
                    self.notes.append(
                        "%s: no permissions on the job or the workflow (repository "
                        "default is not visible here), skipped" % where)
                    continue
                self.check_call(where, job["uses"], ceiling, frozenset({rel}))
        return not self.problems


def detect_repo(root):
    r = os.environ.get("GITHUB_REPOSITORY", "")
    if r:
        return r
    try:
        url = subprocess.run(["git", "-C", root, "remote", "get-url", "origin"],
                             capture_output=True, text=True, timeout=10).stdout.strip()
    except (OSError, subprocess.SubprocessError):
        return ""
    m = re.search(r"github\.com[:/]([^/]+/[^/]+?)(?:\.git)?$", url)
    return m.group(1) if m else ""


def main(argv):
    if argv[1:2] == ["--self-test"]:
        return self_test()
    repo, args = "", argv[1:]
    if args[:1] == ["--repo"] and len(args) >= 2:
        repo, args = args[1], args[2:]
    root = args[0] if args else os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    repo = repo or detect_repo(root)
    c = Checker(root, repo)
    ok = c.run()
    for n in c.notes:
        print("note: " + n)
    for p in c.problems:
        print("FAIL: " + p)
    if ok:
        print("reusable-workflow permissions: ok (repo %s)" % (repo or "unknown"))
        return 0
    print("%d permission widening(s): a called job may not ask for more than its "
          "caller job grants, whatever its if: says." % len(c.problems))
    return 1


# ---------------------------------------------------------------- self test
def self_test():
    def tree(files):
        d = tempfile.mkdtemp()
        for name, body in files.items():
            p = os.path.join(d, ".github", "workflows", name)
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "w") as f:
                f.write(body)
        return d

    def run(files, repo="We-Amp/x"):
        c = Checker(tree(files), repo)
        return c.run(), c

    caller = lambda perms, uses="We-Amp/x/.github/workflows/c.yml@main": (
        "on: push\njobs:\n  call:\n%s    uses: %s\n" % (perms, uses))
    P = lambda s: "    permissions:\n" + "".join("      %s\n" % l for l in s)
    failures = []

    def expect(name, files, want_ok, frag=None, notes=None):
        ok, c = run(files)
        text = "\n".join(c.problems)
        if ok != want_ok or (frag and frag not in text) or (notes and notes not in "\n".join(c.notes)):
            failures.append("%s: ok=%s problems=%r notes=%r" % (name, ok, c.problems, c.notes))

    broken = ("on:\n  workflow_call:\njobs:\n  classify:\n    runs-on: x\n    steps:\n      - run: a\n"
              "  rerun:\n    if: github.event_name == 'push'\n    permissions:\n      actions: write\n"
              "      contents: read\n    runs-on: x\n    steps:\n      - run: |\n          permissions:\n            x: y\n")
    expect("broken infra-classify shape", {
        "a.yml": caller(P(["actions: read", "contents: read"])), "c.yml": broken},
        False, "a.yml:call -> .github/workflows/c.yml:rerun: actions: asked write, allowed read")
    expect("local ./ form", {
        "a.yml": caller(P(["actions: read"]), "./.github/workflows/c.yml"), "c.yml": broken},
        False, "actions: asked write")
    expect("fixed split shape", {
        "a.yml": caller(P(["actions: read", "contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  classify:\n    permissions:\n      actions: read\n"
                 "    runs-on: x\n    steps:\n      - run: a\n"}, True)
    expect("caller write allows write", {
        "a.yml": caller(P(["actions: write", "contents: read"])), "c.yml": broken}, True)
    expect("caller write-all", {
        "a.yml": caller("    permissions: write-all\n"), "c.yml": broken}, True)
    expect("caller read-all vs write", {
        "a.yml": caller("    permissions: read-all\n"), "c.yml": broken},
        False, "asked write, allowed read")
    expect("caller {} vs read", {
        "a.yml": caller("    permissions: {}\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      contents: read\n    runs-on: x\n"},
        False, "contents: asked read, allowed none")
    expect("callee {} is fine", {
        "a.yml": caller("    permissions: {}\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions: {}\n    runs-on: x\n"}, True)
    expect("callee flow map", {
        "a.yml": caller("    permissions: {contents: read}\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions: {contents: write}\n    runs-on: x\n"},
        False, "contents: asked write, allowed read")
    expect("callee missing scope counts none", {
        "a.yml": caller(P(["contents: read", "actions: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      contents: read\n    runs-on: x\n"}, True)
    expect("callee write-all vs read", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions: write-all\n    runs-on: x\n"},
        False, "asked write")
    expect("job inherits callee top level", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\npermissions:\n  contents: write\njobs:\n  j:\n    runs-on: x\n"},
        False, "contents: asked write, allowed read")
    expect("job without permissions inherits caller", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n"}, True)
    expect("caller top-level used when job has none", {
        "a.yml": "on: push\npermissions:\n  contents: read\njobs:\n  call:\n"
                 "    uses: We-Amp/x/.github/workflows/c.yml@main\n",
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      contents: write\n    runs-on: x\n"},
        False, "asked write, allowed read")
    nested_c = ("on:\n  workflow_call:\njobs:\n  mid:\n    permissions:\n      contents: read\n"
                "    uses: ./.github/workflows/d.yml\n")
    expect("nested call over the ceiling", {
        "a.yml": caller(P(["contents: read"])), "c.yml": nested_c,
        "d.yml": "on:\n  workflow_call:\njobs:\n  leaf:\n    permissions:\n      contents: read\n"
                 "      actions: write\n    runs-on: x\n"},
        False, "c.yml:mid -> .github/workflows/d.yml:leaf: actions: asked write, allowed none")
    expect("nested caller widens the outer", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": nested_c.replace("contents: read", "contents: write"),
        "d.yml": "on:\n  workflow_call:\njobs:\n  leaf:\n    runs-on: x\n"},
        False, "c.yml:mid: contents: asked write, allowed read")
    expect("nested ok", {
        "a.yml": caller(P(["contents: read"])), "c.yml": nested_c,
        "d.yml": "on:\n  workflow_call:\njobs:\n  leaf:\n    runs-on: x\n"}, True)
    expect("cross-repo call skipped", {
        "a.yml": caller(P(["contents: read"]), "Other/repo/.github/workflows/c.yml@main")},
        True, None, "calls another repository (other/repo)")
    expect("no permissions on caller skipped", {
        "a.yml": caller("", "./.github/workflows/c.yml"), "c.yml": broken},
        True, None, "repository default")
    expect("missing callee file", {"a.yml": caller(P(["contents: read"]))}, False, "not found")
    expect("comments and quotes", {
        "a.yml": caller(P(["'actions': \"read\"  # why", "contents: read"])), "c.yml": broken},
        False, "actions: asked write, allowed read")
    if failures:
        print("self-test FAILED:\n  " + "\n  ".join(failures))
        return 1
    print("check_reusable_permissions self-test: all checks passed")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
