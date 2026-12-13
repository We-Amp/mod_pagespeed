#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Reusable-workflow permission-widening gate (BLOCKING, PR CI).

    check_reusable_permissions.py [--repo OWNER/REPO] [--default-perms SCOPE=LEVEL,...] [tree-root]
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
the workflow's) gets the repository default, which is a repository setting
the gate cannot see: it fails closed against the restricted default
contents=read,packages=read (override with --default-perms). Levels order
none < read < write; `read-all` and `write-all` are a level for EVERY scope,
`{}` is none, a scope missing from an explicit map counts as none. Calls into
other repositories are skipped with a note. `@ci-dev` and other non-default
refs to this repository are compared against the working tree's callee.

The gate fails closed on what it cannot read: an unknown permissions value or
level, a flow-style or empty `jobs`, a job that is not a block mapping, an
anchored or multi-line `permissions:`, an alias or `<<` where a job, its
permissions or its uses are defined, and a duplicate key at the top, jobs,
job or permissions level.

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
class FlowMap(dict):
    """A `{...}` flow mapping (as opposed to a block mapping)."""


class Unreadable(str):
    """A value the reader could not interpret; carries the reason."""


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
    """One-line `{}` / `{a: b, c: d}` -> FlowMap; a one-line scalar -> str;
    anything else (multi-line or nested flow) -> Unreadable."""
    v = v.strip()
    if v.startswith("{"):
        if not v.endswith("}") or v.count("{") != 1 or v.count("}") != 1 or "[" in v:
            return Unreadable("multi-line or nested flow mapping")
        d = FlowMap()
        inner = v[1:-1].strip()
        for part in (inner.split(",") if inner else []):
            if not part.strip():
                continue
            k, sep, x = part.partition(":")
            if not sep or not k.strip() or not x.strip():
                return Unreadable("flow mapping entry without key or value")
            d[_unquote(k)] = _unquote(x)
        return d
    if v.startswith("["):
        return Unreadable("flow sequence")
    if v.startswith("*"):
        return Unreadable("alias")
    if v[:1] in "'\"" and (len(v) < 2 or v[-1] != v[0]):
        return Unreadable("multi-line quoted scalar")
    return _unquote(v)


def _guarded(path):
    """Mapping levels whose structure the gate relies on: top level, jobs,
    one job, and a permissions map."""
    return (len(path) == 0 or path == ["jobs"]
            or (len(path) == 2 and path[0] == "jobs")
            or path == ["permissions"]
            or (len(path) == 3 and path[0] == "jobs" and path[2] == "permissions"))


def parse(text):
    """-> (root, errors). Nested dicts of the block mappings in `text`.
    Sequences and block scalars are skipped whole, plain-scalar continuation
    lines are skipped, flow maps become FlowMap, `key: &anchor` opens a
    mapping. Aliases, `<<` and duplicate keys at a guarded level are errors."""
    root, errors = {}, []
    stack = [(-1, root, [])]  # (indent, mapping, path)
    skip_gt = None            # skip lines indented deeper than this
    skip_kind = None          # "block", "seq" or "plain"
    last_scalar = None        # (mapping, key) of the last scalar-valued key
    pending = None            # (mapping, key, child, indent) of the last empty key
    for lineno, raw in enumerate(text.splitlines(), 1):
        if not raw.strip():
            continue
        indent = len(raw) - len(raw.lstrip(" "))
        if skip_gt is not None:
            if indent > skip_gt:
                if skip_kind == "plain" and last_scalar is not None:
                    m_, k_ = last_scalar
                    if not isinstance(m_.get(k_), Unreadable):
                        m_[k_] = Unreadable("multi-line plain scalar")
                    last_scalar = None
                continue
            skip_gt, skip_kind = None, None
        line = _strip_comment(raw)
        body = line.strip()
        if not body or body in ("---", "...") or body.startswith("%"):
            continue
        if body.startswith("- ") or body == "-":
            if pending and not pending[2] and indent >= pending[3]:
                pending[0][pending[1]] = Unreadable("sequence")
            pending = None
            skip_gt, skip_kind = indent, "seq"
            continue
        m = re.match(r"""^("[^"]*"|'[^']*'|[^\s:'"][^:]*?)\s*:(?:\s+(.*))?$""", body)
        if not m:
            if pending and not pending[2] and indent > pending[3]:
                pending[0][pending[1]] = Unreadable("scalar on the next line")
            else:
                errors.append("line %d: cannot read %r" % (lineno, body[:40]))
            pending = None
            continue
        key = _unquote(m.group(1))
        val = (m.group(2) or "").strip()
        while stack and stack[-1][0] >= indent:
            stack.pop()
        _, cur, path = stack[-1]
        guarded = _guarded(path)
        if guarded and key in cur:
            errors.append("line %d: duplicate key %r" % (lineno, key))
        if guarded and key == "<<":
            errors.append("line %d: merge key (<<) is not supported" % lineno)
        am = re.match(r"^&\S+(?:\s+(.*))?$", val)
        anchored = bool(am)
        if am:
            val = (am.group(1) or "").strip()
        top_or_job = path == [] or (len(path) == 2 and path[0] == "jobs")
        if val.startswith("*") and (
                (top_or_job and key in ("permissions", "uses", "jobs"))
                or path == ["jobs"] or (guarded and path[-1:] == ["permissions"])):
            errors.append("line %d: alias value for %r is not supported" % (lineno, key))
        if val == "":
            child = {}
            if anchored and key == "permissions" and top_or_job:
                cur[key] = Unreadable("anchored permissions")
                child = {}
            else:
                cur[key] = child
            stack.append((indent, child, path + [key]))
            pending = (cur, key, child, indent)
            last_scalar = None
        elif re.match(r"^[|>][+-]?\d*$", val):
            cur[key] = Unreadable("block scalar") if key in ("uses", "permissions") else ""
            skip_gt, skip_kind = indent, "block"
            pending, last_scalar = None, None
        else:
            cur[key] = _flow(val)
            skip_gt, skip_kind = indent, "plain"
            pending, last_scalar = None, (cur, key)
    return root, errors


# ---------------------------------------------------------------- permissions
DEFAULT_CEILING = {"contents": 1, "packages": 1}


def perm_map(v):
    """A parsed `permissions:` value -> {scope: level} (the key "*" is the
    level of every scope not named), or None when absent. Raises ValueError
    for anything that is not read-all / write-all / {} / a map of known
    levels."""
    if v is None:
        return None
    if isinstance(v, Unreadable):
        raise ValueError("unreadable permissions (%s)" % v)
    if isinstance(v, str):
        if v == "read-all":
            return {"*": 1}
        if v == "write-all":
            return {"*": 2}
        raise ValueError("unknown permissions value %r" % v)
    if isinstance(v, dict):
        if not v and not isinstance(v, FlowMap):
            raise ValueError("permissions has no value (use {} for none)")
        out = {}
        for k, x in v.items():
            if not isinstance(x, str) or isinstance(x, Unreadable) or x not in LEVEL:
                raise ValueError("%s: unknown level %r" % (k, x))
            out[k] = LEVEL[x]
        return out
    raise ValueError("unreadable permissions")


def level(pm, scope):
    return pm.get(scope, pm.get("*", 0))


def widenings(asked, allowed):
    """[(scope, asked level, allowed level)] where `asked` exceeds `allowed`."""
    out = []
    for scope in sorted((set(asked) | set(allowed)) - {"*"}):
        a, b = level(asked, scope), level(allowed, scope)
        if a > b:
            out.append((scope, a, b))
    if asked.get("*", 0) > allowed.get("*", 0):
        out.append(("(every other scope)", asked["*"], allowed.get("*", 0)))
    return out


# ---------------------------------------------------------------- the check
BAD = object()  # a permissions value that was reported as unreadable


class Checker:
    def __init__(self, root, repo, default_ceiling=None):
        self.root = root
        self.repo = (repo or "").lower()
        self.default = DEFAULT_CEILING if default_ceiling is None else default_ceiling
        self.cache = {}
        self.structure = []  # unreadable or hidden structure
        self.widen = []      # a called job asks for more than its caller grants
        self.reached = set()
        self.notes = []

    def _perm(self, v, where):
        try:
            return perm_map(v)
        except ValueError as e:
            self.structure.append("%s: %s" % (where, e))
            return BAD

    def load(self, rel):
        """-> {"top": pm|None|BAD, "jobs": {jid: (pm|None|BAD, uses|None)}} or
        None when the file is missing. Structure problems are reported once."""
        if rel in self.cache:
            return self.cache[rel]
        try:
            with open(os.path.join(self.root, rel), encoding="utf-8") as f:
                wf, errs = parse(f.read())
        except OSError:
            self.cache[rel] = None
            return None
        for e in errs:
            self.structure.append("%s: %s" % (rel, e))
        on = wf.get("on", wf.get("true"))
        if isinstance(on, str) and not isinstance(on, Unreadable):
            triggers = {on}
        elif isinstance(on, dict):
            triggers = set(on)
        else:
            triggers = {"?"}  # unreadable: assume it has its own triggers
        info = {"top": self._perm(wf.get("permissions"), rel + ":permissions"), "jobs": {},
                "called_only": triggers == {"workflow_call"}}
        jobs = wf.get("jobs")
        if (not isinstance(jobs, dict) or isinstance(jobs, FlowMap) or not jobs):
            self.structure.append(
                "%s: `jobs` is not a non-empty block mapping (flow style hides jobs from this gate)" % rel)
            jobs = {}
        for jid, job in jobs.items():
            where = "%s:%s" % (rel, jid)
            if not isinstance(job, dict) or isinstance(job, FlowMap) or isinstance(job, Unreadable):
                self.structure.append("%s: job is not a block mapping" % where)
                continue
            uses = job.get("uses")
            if uses is not None and (not isinstance(uses, str) or isinstance(uses, Unreadable)):
                self.structure.append("%s: unreadable uses" % where)
                uses = None
            info["jobs"][jid] = (self._perm(job.get("permissions"), where + ":permissions"), uses)
        self.cache[rel] = info
        return info

    def resolve(self, uses):
        """-> (relpath, None) for this repo, (None, note) to skip. Any ref of
        this repository is compared against the working tree's callee."""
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
        self.reached.add(rel)
        info = self.load(rel)
        if info is None:
            self.structure.append("%s: called file %s not found in the tree" % (where, rel))
            return
        top = info["top"]
        for jid, (jp, nested) in info["jobs"].items():
            callee = "%s:%s" % (rel, jid)
            eff = jp if jp is not None else top
            if eff is BAD:
                continue
            if eff is not None:
                for scope, asked, allowed in widenings(eff, ceiling):
                    self.widen.append(
                        "%s -> %s: %s: asked %s, allowed %s"
                        % (where, callee, scope, NAME[asked], NAME[allowed]))
            else:
                eff = ceiling  # inherits, never widens
            if nested:
                self.check_call(callee, nested, eff, chain | {rel})

    def run(self):
        files = sorted(glob.glob(os.path.join(self.root, ".github", "workflows", "*.yml"))
                       + glob.glob(os.path.join(self.root, ".github", "workflows", "*.yaml")))
        rels = [os.path.relpath(p, self.root).replace(os.sep, "/") for p in files]
        for rel in rels:
            self.load(rel)
        for rel in rels:
            info = self.cache.get(rel)
            if not info:
                continue
            for jid, (jp, uses) in info["jobs"].items():
                if not uses:
                    continue
                where = "%s:%s" % (rel, jid)
                ceiling = jp if jp is not None else info["top"]
                if ceiling is BAD:
                    continue
                if ceiling is None and info["called_only"]:
                    continue  # only ever run through a caller: the recursion checks it
                if ceiling is None:
                    ceiling = self.default
                    self.notes.append(
                        "%s: no permissions on the job or the workflow; checked against the "
                        "restricted default %s" % (where, fmt(self.default)))
                self.check_call(where, uses, ceiling, frozenset({rel}))
        for rel in rels:
            info = self.cache.get(rel)
            if info and info["called_only"] and rel not in self.reached:
                self.notes.append(
                    "%s: only a workflow_call file and no caller in this repository reaches it; "
                    "its jobs were not checked against any ceiling" % rel)
        self.structure = list(dict.fromkeys(self.structure))
        self.widen = list(dict.fromkeys(self.widen))
        return not self.problems

    @property
    def problems(self):
        return self.structure + self.widen


def fmt(pm):
    return ",".join("%s=%s" % (k, NAME[v]) for k, v in sorted(pm.items())) or "{}"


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
    repo, args, default = "", argv[1:], None
    while args[:1] in (["--repo"], ["--default-perms"]) and len(args) >= 2:
        if args[0] == "--repo":
            repo = args[1]
        else:  # e.g. contents=read,packages=read ("" or "none" for no permissions)
            default = {}
            for part in args[1].split(","):
                if "=" in part:
                    k, _, v = part.partition("=")
                    default[k.strip()] = LEVEL[v.strip()]
        args = args[2:]
    root = args[0] if args else os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    repo = repo or detect_repo(root)
    c = Checker(root, repo, default)
    ok = c.run()
    for n in c.notes:
        print("note: " + n)
    for p in c.problems:
        print("FAIL: " + p)
    if ok:
        print("reusable-workflow permissions: ok (repo %s)" % (repo or "unknown"))
        return 0
    if c.structure:
        print("%d structure error(s): the gate cannot read this, so it cannot vouch for it."
              % len(c.structure))
    if c.widen:
        print("%d permission widening(s): a called job may not ask for more than its "
              "caller job grants, whatever its if: says." % len(c.widen))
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

    def run(files, repo="We-Amp/x", default=None):
        c = Checker(tree(files), repo, default)
        return c.run(), c

    caller = lambda perms, uses="We-Amp/x/.github/workflows/c.yml@main": (
        "on: push\njobs:\n  call:\n%s    uses: %s\n" % (perms, uses))
    P = lambda s: "    permissions:\n" + "".join("      %s\n" % l for l in s)
    failures, count = [], [0]

    def expect(name, files, want_ok, frag=None, notes=None, default=None, no_note=None):
        count[0] += 1
        ok, c = run(files, default=default)
        text = "\n".join(c.problems)
        if ok != want_ok or (frag and frag not in text) or (notes and notes not in "\n".join(c.notes)) \
                or (no_note and no_note in "\n".join(c.notes)):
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
    expect("missing callee file", {"a.yml": caller(P(["contents: read"]))}, False, "not found")
    expect("comments and quotes", {
        "a.yml": caller(P(["'actions': \"read\"  # why", "contents: read"])), "c.yml": broken},
        False, "actions: asked write, allowed read")

    # --- fail closed on a caller without permissions
    expect("no caller permissions fails closed", {
        "a.yml": caller("", "./.github/workflows/c.yml"), "c.yml": broken},
        False, "actions: asked write, allowed none", "restricted default")
    expect("no caller permissions, fine callee", {
        "a.yml": caller("", "./.github/workflows/c.yml"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n"}, True)
    expect("default override", {
        "a.yml": caller("", "./.github/workflows/c.yml"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      issues: write\n    runs-on: x\n"},
        True, default={"issues": 2})
    # --- read-all / write-all are a level for every scope
    expect("write-all caller, new scopes", {
        "a.yml": caller("    permissions: write-all\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      repository-projects: write\n"
                 "      artifact-metadata: write\n    runs-on: x\n"}, True)
    expect("read-all caller, write of a new scope", {
        "a.yml": caller("    permissions: read-all\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      artifact-metadata: write\n    runs-on: x\n"},
        False, "artifact-metadata: asked write, allowed read")
    expect("write-all callee, read-all caller", {
        "a.yml": caller("    permissions: read-all\n"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions: write-all\n    runs-on: x\n"},
        False, "(every other scope): asked write, allowed read")
    expect("read-all callee, map caller", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions: read-all\n    runs-on: x\n"},
        False, "(every other scope): asked read, allowed none")
    # --- nested calls that INHERIT, 2 and 3 levels deep
    leaf = "on:\n  workflow_call:\njobs:\n  leaf:\n    permissions:\n      actions: write\n    runs-on: x\n"
    inh = lambda nxt: ("on:\n  workflow_call:\njobs:\n  mid:\n    uses: ./.github/workflows/%s\n" % nxt)
    expect("inherit, 2 levels", {
        "a.yml": caller(P(["contents: read"])), "c.yml": inh("d.yml"), "d.yml": leaf},
        False, "c.yml:mid -> .github/workflows/d.yml:leaf: actions: asked write, allowed none")
    expect("inherit, 3 levels", {
        "a.yml": caller(P(["contents: read"])), "c.yml": inh("d.yml"), "d.yml": inh("e.yml"), "e.yml": leaf},
        False, "d.yml:mid -> .github/workflows/e.yml:leaf: actions: asked write, allowed none")
    expect("inherit, 3 levels, caller grants", {
        "a.yml": caller(P(["actions: write"])), "c.yml": inh("d.yml"), "d.yml": inh("e.yml"), "e.yml": leaf}, True)
    expect("nested ceiling is the middle one, not the outer", {
        "a.yml": caller(P(["actions: write", "contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  mid:\n    permissions:\n      contents: read\n"
                 "    uses: ./.github/workflows/d.yml\n", "d.yml": leaf},
        False, "d.yml:leaf: actions: asked write, allowed none")
    # --- the reader skips what it must
    expect("zero-indent sequence", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n    steps:\n    - name: a\n"
                 "      permissions:\n        actions: write\n    - run: b\n    permissions:\n"
                 "      contents: read\n"}, True)
    expect("block scalar holding permissions", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n    steps:\n      - run: |\n"
                 "          x\n    env:\n      NOTE: |\n        permissions:\n          actions: write\n"
                 "    permissions:\n      contents: read\n"}, True)
    expect("block scalar at job-key depth", {
        "a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n    description: |\n"
                 "      permissions:\n        actions: write\n"}, True)
    # --- fail closed on what cannot be read
    wfc = lambda body: {"a.yml": caller(P(["contents: read"])),
                        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n" + body}
    expect("anchored permissions", wfc("    permissions: &p\n      contents: read\n"), False, "anchored permissions")
    expect("permissions alias", wfc("    permissions: *p\n"), False, "alias value")
    expect("multi-line flow permissions", wfc("    permissions: {contents: read,\n      actions: write}\n"),
           False, "multi-line or nested flow mapping")
    expect("scope value on the next line", wfc("    permissions:\n      contents:\n        write\n"),
           False, "scalar on the next line")
    expect("writeall", wfc("    permissions: writeall\n"), False, "unknown permissions value")
    expect("unknown level", wfc("    permissions:\n      contents: admin\n"), False, "unknown level")
    expect("empty permissions", wfc("    permissions:\n"), False, "no value")
    expect("sequence permissions", wfc("    permissions:\n      - contents\n"), False, "sequence")
    expect("flow-style jobs", {"a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs: {j: {runs-on: x, permissions: write-all}}\n"},
        False, "not a non-empty block mapping")
    expect("flow-style job", {"a.yml": caller(P(["contents: read"])),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j: {runs-on: x, permissions: write-all}\n"},
        False, "job is not a block mapping")
    expect("no jobs", {"a.yml": "on: push\n"}, False, "not a non-empty block mapping")
    expect("anchor on a sibling key does not reparent", wfc("")
           | {"c.yml": "on:\n  workflow_call:\nx-j: &j\n  permissions:\n    actions: write\n"
                       "jobs:\n  j:\n    runs-on: x\n"}, True)
    expect("multi-line plain if does not reparent", wfc("")
           | {"c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n    permissions:\n"
                       "      actions: write\n    if: a ||\n      b\n        permissions: {}\n"},
           False, "actions: asked write")
    expect("continuation under plain permissions scalar", wfc("    permissions: read-all\n      extra\n"),
           False, "multi-line plain scalar")
    expect("alias job", wfc("") | {"c.yml": "on:\n  workflow_call:\njobs:\n  j: *x\n"}, False, "alias value")
    expect("merge key", wfc("    <<: *base\n"), False, "merge key")
    expect("duplicate permissions", wfc("    permissions:\n      contents: read\n    permissions: {}\n"),
           False, "duplicate key 'permissions'")
    expect("duplicate scope", wfc("    permissions:\n      contents: read\n      contents: write\n"),
           False, "duplicate key 'contents'")
    expect("duplicate job", {"a.yml": "on: push\njobs:\n  j:\n    runs-on: x\n  j:\n    runs-on: y\n"},
           False, "duplicate key 'j'")
    expect("duplicate uses", {"a.yml": "on: push\njobs:\n  j:\n    uses: ./a\n    uses: ./b\n"},
           False, "duplicate key 'uses'")
    expect("steps anchors and aliases still parse", wfc("")
           | {"c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    runs-on: x\n    env: &e\n      A: b\n"
                       "    steps: &s\n      - run: a\n  k:\n    runs-on: x\n    env: *e\n    steps: *s\n"}, True)
    # callees outside the scanned directory are reached only through the recursion
    sub = lambda nxt: ("on:\n  workflow_call:\njobs:\n  mid:\n    permissions:\n      contents: read\n"
                       "    uses: ./.github/workflows/%s\n" % nxt)
    expect("middle ceiling beats the outer one", {
        "a.yml": caller(P(["actions: write", "contents: read"]), "./.github/workflows/sub/c.yml"),
        "sub/c.yml": sub("sub/d.yml"), "sub/d.yml": leaf},
        False, "sub/d.yml:leaf: actions: asked write, allowed none")
    # --- follow-ups
    expect("block scalar uses", {"a.yml": "on: push\njobs:\n  j:\n    permissions: {}\n    uses: >-\n"
           "      ./.github/workflows/c.yml\n"}, False, "unreadable uses")
    ex = "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      issues: write\n    runs-on: x\n"
    expect("caller top-level above the default ceiling", {
        "a.yml": "on: push\npermissions:\n  contents: read\n  issues: write\njobs:\n  call:\n"
                 "    uses: ./.github/workflows/c.yml\n", "c.yml": ex}, True)
    expect("default ceiling does not grant contents: write", {
        "a.yml": caller("", "./.github/workflows/c.yml"),
        "c.yml": "on:\n  workflow_call:\njobs:\n  j:\n    permissions:\n      contents: write\n    runs-on: x\n"},
        False, "contents: asked write, allowed read")
    expect("unreadable triggers are not called-only", {
        "a.yml": "on: push\njobs:\n  k:\n    runs-on: x\n",
        "c.yml": "on: [workflow_call]\njobs:\n  mid:\n    uses: ./.github/workflows/d.yml\n",
        "d.yml": leaf}, False, "d.yml:leaf: actions: asked write, allowed none")
    expect("empty jobs block", {"a.yml": "on: push\njobs:\n"}, False, "not a non-empty block mapping")
    expect("reached called-only file gets no unreached note", {
        "a.yml": caller(P(["issues: write"])), "c.yml": ex}, True, no_note="no caller in this repository")
    expect("unreached called-only file is noted", {
        "a.yml": "on: push\njobs:\n  k:\n    runs-on: x\n", "c.yml": ex}, True, None,
        "c.yml: only a workflow_call file and no caller")
    if failures:
        print("self-test FAILED:\n  " + "\n  ".join(failures))
        return 1
    print("check_reusable_permissions self-test: all %d checks passed" % count[0])
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
