#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Names the system tests that no lane of a night runs.

    never_run_tests.py --run <run id>     read the logs of that nightly run
    never_run_tests.py <log> ...          read these job logs instead
    never_run_tests.py --release <commit> [--exception <reason>]
                                          is there a judged night for it?
    never_run_tests.py --self-test

A test may skip in a lane that lacks what it needs, but must run in another
one; of a test with parameters, one case that runs is enough. This reads the
case lines (pytest -v) in the logs of the jobs in LANES and fails for a test
that skips in every lane and for a test in FOLDERS that no lane collects.
test/system/never_run.txt lists the known tests, or whole files, each with its
reason; an entry that does run now fails, so that the list stays true.

A test that needs something only some runners of a lane have runs on one night
and skips on another. Its reason starts with "some runners:". Such an entry
names one test; it may pass or skip, and fails for any other outcome, when no
lane collects the test, and when the test is gone.

The cases read from a log must add up to pytest's own totals. When they do
not, the check fails because it could not read the log, and says nothing about
the tests.

A night in which a lane was skipped or failed proves nothing about the tests
of the others. It is not judged: exit 0, with a warning, a line in the job
summary, and without the output judged=true (GITHUB_OUTPUT), on which
nightly.yml runs its step "The night was judged". --release looks for that
step: it wants a judged night on master at the commit or before it, with no
change to a test or a lane (LANE_FILES) in between, and otherwise says what is
missing and exits 1. A night dispatched by hand with full_tier counts like a
scheduled one, so a commit that cannot wait gets its own. --exception lets a
commit without a judged night pass; the reason is required, and is in the
output and in the job summary. The reason is public: do not name an
unpublished fix in it. --release needs a checkout with the history.

--run and --release need the gh command and a token that may read Actions;
GITHUB_REPOSITORY names the repository.
"""

import ast
import collections
import contextlib
import io
import json
import os
import re
import subprocess
import sys
import time
from typing import Dict, Iterable, List, Optional, Set, Tuple

LANES = (
    "nightly / Apache system tests (daemon lane)",
    "nightly / nginx system tests (daemon lane)",
    "nightly / Shared-cache check (Apache, nginx)",
    "full / Apache System Tests",
    "full / Nginx System Tests",
    "full / Windows AppVerif",
)
# "" is test/system itself. The other folders hold tests of the test tools,
# which Bazel runs, and the Envoy lane, which is not part of the night.
FOLDERS = ("", "automatic/", "iis/", "nginx/", "system/")
# What decides which tests a lane runs.
LANE_FILES = ("test/system", "docker", "tools/ci/never_run_tests.py",
              "tools/ci/systest_parts.sh",
              ".github/workflows/nightly.yml", ".github/workflows/pipeline-nightly.yml",
              ".github/workflows/pipeline-full.yml")
SOME_RUNNERS = "some runners:"
JOB, STEP = "System tests no lane runs", "The night was judged"
NIGHTS = 20

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SYSTEM = os.path.join(ROOT, "test", "system")
WORKFLOWS = os.path.join(ROOT, ".github", "workflows")

# The time stamp of a job log, and colours.
NOISE = re.compile(r"^\ufeff?\d{4}-\d\d-\d\dT[\d:.]+Z ?|\x1b\[[0-9;]*[A-Za-z]")
# No \b at the end: the reason of a skip that is too long for the line follows
# without a space ("SKIPPEDn) [  6%]").
CASE = re.compile(r"(\S+\.py::[\w:]+)(?:\[.*?\])? "
                  r"(PASSED|FAILED|ERROR|XFAIL|XPASS|SKIPPED)")
# A test that prints has its outcome on a later line.
OPEN_CASE = re.compile(r"(\S+\.py::[\w:]+)(?:[\[ ]|$)")
OUTCOME = re.compile(r"(PASSED|FAILED|XFAIL|XPASS|SKIPPED|ERROR(?= *(?:\[|$)))")
TOTALS = re.compile(r"=+ (.*\d+ \w+.*) in [\d.]+s.*=+$")
WORDS = {"passed": "PASSED", "failed": "FAILED", "skipped": "SKIPPED",
         "xfailed": "XFAIL", "xpassed": "XPASS", "error": "ERROR", "errors": "ERROR"}


def sessions(log: str) -> Iterable[Tuple[List[Tuple[str, str]], Optional[Dict[str, int]]]]:
    """(name and outcome of each case, pytest's totals) for each pytest run."""
    found: Optional[List[Tuple[str, str]]] = None
    pending = ""
    cases_over = False
    for raw in log.splitlines():
        line = NOISE.sub("", raw)
        if re.match(r"=+ test session starts =+$", line):
            if found is not None:
                yield found, None
            found, pending, cases_over = [], "", False
            continue
        if found is None:
            continue
        totals = TOTALS.match(line)
        if totals:
            count = {}
            for number, word in re.findall(r"(\d+) (\w+)", totals.group(1)):
                if word in WORDS:
                    count[WORDS[word]] = int(number)
            yield found, count
            found = None
            continue
        # Failures, warnings: sections that name tests as well.
        cases_over = cases_over or bool(re.match(r"=+ [A-Za-z ]+ =+$", line))
        if cases_over:
            continue
        case, started, outcome = CASE.match(line), OPEN_CASE.match(line), OUTCOME.match(line)
        if case:
            found.append((_name(case.group(1)), case.group(2)))
            pending = ""
        elif started:
            pending = _name(started.group(1))
        elif outcome and pending:
            found.append((pending, outcome.group(1)))
            pending = ""
    if found is not None:
        yield found, None


def _name(name: str) -> str:
    return name.replace("\\", "/").split("test/system/")[-1]


def read_lane(log: str) -> Tuple[List[Tuple[str, str]], str]:
    """(the cases of a lane, why its log could not be read)."""
    cases: List[Tuple[str, str]] = []
    runs = list(sessions(log))
    if not runs:
        return [], "no pytest run in it"
    for i, (found, totals) in enumerate(runs):
        if totals is None:
            # A lane may try again after a run that did not get to its end.
            if i + 1 < len(runs):
                continue
            return [], "the last pytest run has no totals"
        read = dict(collections.Counter(outcome for _, outcome in found))
        if read != totals:
            return [], f"found {read}, pytest counted {totals}"
        cases += found
    return cases, ""


def tests_in(source: str) -> List[str]:
    """The tests a file defines, as pytest names them (inherited ones not)."""
    names = []
    for node in ast.parse(source).body:
        if isinstance(node, ast.FunctionDef) and node.name.startswith("test_"):
            names.append(node.name)
        if isinstance(node, ast.ClassDef) and node.name.startswith("Test"):
            names += [f"{node.name}::{f.name}" for f in node.body
                      if isinstance(f, ast.FunctionDef) and f.name.startswith("test_")]
    return names


def parse_known(text: str) -> Dict[str, str]:
    known = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            name, _, reason = line.partition(" ")
            if not reason.strip():
                raise SystemExit(f"never_run.txt: no reason for {name}")
            if reason.strip().startswith(SOME_RUNNERS):
                if "::" not in name:
                    raise SystemExit(f"never_run.txt: {name}: \"{SOME_RUNNERS}\" is for "
                                     "one test, not for a file")
                if not reason.partition(SOME_RUNNERS)[2].strip():
                    raise SystemExit(f"never_run.txt: no reason for {name}")
            known[name] = reason.strip()
    return known


def check(logs: Dict[str, str], tests: Iterable[str], known: Dict[str, str]) -> List[str]:
    unread = []
    ran: Set[str] = set()
    skipped: Set[str] = set()
    outcomes: Dict[str, Set[str]] = collections.defaultdict(set)
    for lane, log in logs.items():
        cases, why = read_lane(log)
        if why:
            unread.append(f"could not read the log of {lane}: {why}")
        for name, outcome in cases:
            (skipped if outcome == "SKIPPED" else ran).add(name)
            outcomes[name].add(outcome)
    if unread:
        return unread
    never = {name: "skips in every lane" for name in skipped - ran}
    never.update((name, "no lane collects this test")
                 for name in tests if name not in ran | skipped)
    some = {name for name, reason in known.items() if reason.startswith(SOME_RUNNERS)}
    known = {name: reason for name, reason in known.items() if name not in some}
    errors = []
    for name in sorted(some):
        if name not in outcomes:
            errors.append(f"{name}: no lane collects this test, or it is gone")
        elif outcomes[name] - {"PASSED", "SKIPPED"}:
            errors.append(f"{name}: may pass or skip, but was "
                          f"{', '.join(sorted(outcomes[name]))}")
        never.pop(name, None)
    errors += [f"{name}: {never[name]}" for name in sorted(never)
              if name not in known and name.split("::")[0] not in known]
    errors += [f"{entry}: runs now, or is gone; remove it from never_run.txt"
               for entry in sorted(known)
               if not any(name == entry or name.startswith(entry + "::") for name in never)]
    return errors


def _gh(*args: str) -> str:
    """gh api, up to five tries when the server or the network fails."""
    for delay in (10, 20, 40, 80, 0):
        done = subprocess.run(["gh", "api", *args], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, encoding="utf-8", errors="replace")
        if done.returncode == 0:
            return done.stdout
        # 404: the log of a job that has just ended may not be there yet.
        if not delay or re.search(r"HTTP 4(?!04|08|29)\d\d", done.stderr):
            break
        print(f"gh api failed, again in {delay}s: {done.stderr[:200]}", file=sys.stderr)
        time.sleep(delay)
    raise SystemExit(f"::error::gh api {args[-1]}: {done.stderr[:300]}")


def night(run: str) -> Dict[str, str]:
    """The logs of the lanes, or nothing when a lane did not succeed."""
    path = f"repos/{os.environ['GITHUB_REPOSITORY']}/actions"
    lines = _gh("--paginate", "--jq", ".jobs[] | [.name, .conclusion, .id] | @json",
                f"{path}/runs/{run}/jobs?per_page=100")
    jobs = {name: (conclusion, job) for name, conclusion, job in
            map(json.loads, lines.splitlines())}
    missing = [lane for lane in LANES if lane not in jobs]
    if missing:
        raise SystemExit(f"::error::this run has no job {missing}: update LANES")
    other = [f"{lane} ({jobs[lane][0]})" for lane in LANES if jobs[lane][0] != "success"]
    if other:
        text = f"Not judged, these lanes did not succeed: {', '.join(other)}"
        print(f"::warning::{text}")
        _append("GITHUB_STEP_SUMMARY", f"### System tests no lane runs\n\n{text}.")
        return {}
    # Job logs hold escape sequences, which gh prints only when told to.
    return {lane: _gh("--allow-escape-sequences", f"{path}/jobs/{jobs[lane][1]}/logs")
            for lane in LANES}


def _git(*args: str) -> "subprocess.CompletedProcess[str]":
    return subprocess.run(["git", "-C", ROOT, *args], stdout=subprocess.PIPE,
                          stderr=subprocess.PIPE, encoding="utf-8")


def release(commit: str) -> str:
    """Why no judged night covers the commit, or nothing when one does."""
    path = f"repos/{os.environ['GITHUB_REPOSITORY']}/actions"
    runs = json.loads(_gh(f"{path}/workflows/nightly.yml/runs"
                          f"?branch=master&status=completed&per_page={NIGHTS}"))
    for run in runs["workflow_runs"]:
        steps = _gh("--paginate", "--jq",
                    f'.jobs[] | select(.name == "{JOB}") | .steps[]'
                    f' | select(.name == "{STEP}") | .conclusion',
                    f"{path}/runs/{run['id']}/jobs?per_page=100").split()
        head = run["head_sha"]
        if steps != ["success"]:
            continue
        ancestor = _git("merge-base", "--is-ancestor", head, commit)
        if ancestor.returncode > 1:
            raise SystemExit(f"::error::git merge-base (is the history fetched?): "
                             f"{ancestor.stderr[:300]}")
        if ancestor.returncode:
            continue
        changed = _git("diff", "--name-only", head, commit, "--", *LANE_FILES)
        if changed.returncode:
            raise SystemExit(f"::error::git diff: {changed.stderr[:300]}")
        night_of = f"night {run['id']} of {run['created_at'][:10]} at {head[:12]}"
        if changed.stdout:
            files = changed.stdout.split()
            return (f"the last judged one, {night_of}, is older than changes to "
                    f"{len(files)} files of the tests or lanes, such as {files[0]}")
        print(f"judged: {night_of}")
        return ""
    return f"none of the last {len(runs['workflow_runs'])} nightly runs was judged"


def release_verdict(commit: str, why: str, exception: List[str]) -> int:
    """Says whether the commit may be released; exception: the option's words."""
    if not why:
        return 0
    text = f"no judged night for {commit}: {why}"
    reason = " ".join(" ".join(exception[1:]).split())
    if not reason:
        print(f"::error::{text}{'; an exception needs a reason' if exception else ''}")
        return 1
    print(f"::warning::EXCEPTION, {text}. Reason: {reason}")
    _append("GITHUB_STEP_SUMMARY",
            f"### Released without a judged night\n\n{text}.\n\nReason: {reason}")
    return 0


def _append(variable: str, text: str) -> None:
    if os.environ.get(variable):
        with open(os.environ[variable], "a", encoding="utf-8") as f:
            f.write(text + "\n")


def _read(*path: str) -> str:
    with open(os.path.join(*path), encoding="utf-8", errors="replace") as f:
        return f.read()


def all_tests() -> List[str]:
    return [f"{folder}{name}::{test}" for folder in FOLDERS
            for name in sorted(os.listdir(os.path.join(SYSTEM, folder)))
            if name.startswith("test_") and name.endswith(".py")
            for test in tests_in(_read(SYSTEM, folder, name))]


def self_test() -> None:
    def log(cases: str, totals: str) -> str:
        return (f"noise\n=== test session starts ===\n{cases}"
                f"=== warnings summary ===\nsystem/test_a.py::test_two[c]\n"
                f"=== {totals} in 1.00s (0:00:01) ===\n")

    one, two, three = ("system/test_a.py::T::test_one", "system/test_a.py::test_two",
                       "iis/test_b.py::test_three")
    a = log(f"2026-01-01T00:00:00.0Z {one} PASSED [ 1%]\n"
            f"{two}[a b-1] SKIPPED (needs x) [ 2%]\n"
            f"{two}[c] SKIPPEDn) [  6%]\n", "1 passed, 2 skipped, 3 deselected")
    b = log("test\\system\\system\\test_a.py::T::test_one SKIPPED (y)\n"
            "test\\system\\iis\\test_b.py::test_three some output\n"
            "ERROR ( message: printed )\n==========\nPASSED\n", "1 passed, 1 skipped, 1 warning")
    tests = [one, two, three]
    assert check({"a": a, "b": b}, tests, {}) == [f"{two}: skips in every lane"]
    assert check({"a": a, "b": b}, tests, {two: "why"}) == []
    assert check({"a": a, "b": b}, tests, {"system/test_a.py": "why"}) == []
    # One case that runs is enough.
    c = log(f"{two}[c] PASSED\n", "1 passed")
    assert check({"a": a, "b": b, "c": c}, tests, {}) == []
    four = "system/test_a.py::test_four"
    assert check({"a": a, "b": b}, tests + [four], {two: "why"}) == [
        f"{four}: no lane collects this test"]
    assert check({"a": a, "b": b}, tests, {two: "why", three: "why"}) == [
        f"{three}: runs now, or is gone; remove it from never_run.txt"]
    # A test that only some runners can run: ran, skipped, failed, gone.
    mark = {two: "some runners: needs x"}
    assert check({"a": a, "b": b, "c": c}, tests, mark) == []
    assert check({"a": a, "b": b}, tests, mark) == []
    failed = log(f"{two}[c] FAILED\n", "1 failed")
    assert check({"a": a, "b": b, "c": failed}, tests, mark) == [
        f"{two}: may pass or skip, but was FAILED, SKIPPED"]
    assert check({"a": a, "b": b}, tests, {**mark, four: mark[two]}) == [
        f"{four}: no lane collects this test, or it is gone"]
    # Collected by no lane, though its file still has it: said once.
    assert check({"a": a, "b": b}, tests + [four], {**mark, four: mark[two]}) == [
        f"{four}: no lane collects this test, or it is gone"]
    cut = a[:a.index("=== 1 passed")]
    for broken, words in (("nothing", "no pytest run"), (cut, "no totals"),
                          (a.replace(f"{two}[c] SKIPPEDn", "x"), "pytest counted")):
        errors = check({"a": a, "b": broken}, tests, {})
        assert len(errors) == 1 and words in errors[0], errors
        assert errors[0].startswith("could not read the log of b"), errors
    # A run that broke off and was tried again.
    assert read_lane(cut + a) == read_lane(a)
    assert tests_in("def test_x(): pass\nclass TestY:\n def test_z(self): pass\n"
                    "class _Base:\n def test_no(self): pass\n") == ["test_x", "TestY::test_z"]
    assert parse_known(f"# c\n\n{two} the reason\n") == {two: "the reason"}

    for line in (two, f"{two} some runners:", "system/test_a.py some runners: needs x"):
        try:
            parse_known(line)
        except SystemExit:
            continue
        raise AssertionError(line)

    # An exception without a reason is none.
    with contextlib.redirect_stdout(io.StringIO()):
        assert [release_verdict("c", "none", words) for words in
                ([], ["--exception"], ["--exception", "  "])] == [1, 1, 1]
        assert release_verdict("c", "", []) == 0

    for entry in parse_known(_read(SYSTEM, "never_run.txt")):
        path, *test = entry.split("::")
        text = _read(SYSTEM, path)
        assert all(part in text for part in test), entry
    for lane in LANES:
        tier, _, name = lane.partition(" / ")
        assert f"\n    name: {name}\n" in _read(WORKFLOWS, f"pipeline-{tier}.yml"), lane
    nightly = _read(WORKFLOWS, "nightly.yml")
    assert f"\n    name: {JOB}\n" in nightly and f"\n      - name: {STEP}\n" in nightly
    assert all(os.path.exists(os.path.join(ROOT, path)) for path in LANE_FILES)
    print("self-test passed")


def main(args: List[str]) -> int:
    if args == ["--self-test"]:
        self_test()
        return 0
    if len(args) in (2, 3, 4) and args[0] == "--release" and args[2:3] in ([], ["--exception"]):
        return release_verdict(args[1], release(args[1]), args[2:])
    if len(args) == 2 and args[0] == "--run":
        logs = night(args[1])
        if not logs:
            return 0
    elif args and not args[0].startswith("-"):
        logs = {path: _read(path) for path in args}
    else:
        print(__doc__, file=sys.stderr)
        return 2
    errors = check(logs, all_tests(), parse_known(_read(SYSTEM, "never_run.txt")))
    for error in errors:
        print(f"::error::{error}")
    if errors:
        return 1
    print("every system test runs in at least one lane, or is listed")
    _append("GITHUB_OUTPUT", "judged=true")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
