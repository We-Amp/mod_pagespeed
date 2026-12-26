#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Names the system tests that no lane of a night runs.

    never_run_tests.py --run <run id>     read the logs of that nightly run
    never_run_tests.py <log> ...          read these job logs instead
    never_run_tests.py --self-test

A test may skip in a lane that lacks what it needs, but must run in another
one; of a test with parameters, one case that runs is enough. This reads the
case lines (pytest -v) in the logs of the jobs in LANES and fails for a test
that skips in every lane, for a test file of FOLDERS that no lane starts, and
for a lane whose log has no case lines. test/system/never_run.txt lists the
known ones, each with its reason; an entry that does run now fails too, so
that the list stays true.

A night in which a lane did not succeed proves nothing about the tests of the
others, so it is not judged (exit 0, with a notice). --run needs the gh
command and a token that may read Actions; GITHUB_REPOSITORY names the
repository.
"""

import collections
import json
import os
import re
import subprocess
import sys
from typing import Dict, Iterable, List, Set, Tuple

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

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SYSTEM = os.path.join(ROOT, "test", "system")
CASE = re.compile(
    r"([\w/\\.-]+\.py::.*?) (PASSED|FAILED|ERROR|XFAIL|XPASS|SKIPPED)\b")


def cases(log: str) -> Iterable[Tuple[str, bool]]:
    """(test without its parameters, whether it ran) for every case line."""
    for name, outcome in CASE.findall(log):
        name = name.split("[")[0].replace("\\", "/").split("test/system/")[-1]
        yield name, outcome != "SKIPPED"


def parse_known(text: str) -> Dict[str, str]:
    known = {}
    for line in text.splitlines():
        if line.strip() and not line.startswith("#"):
            name, _, reason = line.partition(" ")
            if not reason.strip():
                raise SystemExit(f"never_run.txt: no reason for {name}")
            known[name] = reason.strip()
    return known


def check(logs: Dict[str, str], files: Iterable[str], known: Dict[str, str]) -> List[str]:
    errors = []
    ran: Set[str] = set()
    skipped: Dict[str, int] = collections.Counter()
    for lane, log in logs.items():
        found = list(cases(log))
        if not found:
            errors.append(f"no test results in the log of {lane}")
        for name, did_run in found:
            if did_run:
                ran.add(name)
            else:
                skipped[name] += 1
    if errors:
        return errors
    started = {name.split("::")[0] for name in ran | set(skipped)}
    never = {name: "skips in every lane" for name in skipped if name not in ran}
    never.update((f, "no lane starts this file") for f in files if f not in started)
    for name in sorted(never):
        if name not in known:
            errors.append(f"{name}: {never[name]}")
    for name in sorted(known):
        if name not in never:
            errors.append(f"{name}: runs now, or is gone; remove it from never_run.txt")
    return errors


def _gh(*args: str) -> str:
    return subprocess.run(["gh", "api", *args], check=True, stdout=subprocess.PIPE,
                          encoding="utf-8", errors="replace").stdout


def night(run: str) -> Dict[str, str]:
    """The logs of the lanes, or nothing when a lane did not succeed."""
    path = f"repos/{os.environ['GITHUB_REPOSITORY']}/actions"
    lines = _gh("--paginate", f"{path}/runs/{run}/jobs?per_page=100",
                "--jq", ".jobs[] | [.name, .conclusion, .id] | @json")
    jobs = {name: (conclusion, job) for name, conclusion, job in
            map(json.loads, lines.splitlines())}
    missing = [lane for lane in LANES if lane not in jobs]
    if missing:
        raise SystemExit(f"::error::this run has no job {missing}: update LANES")
    failed = [lane for lane in LANES if jobs[lane][0] != "success"]
    if failed:
        print(f"::notice::not judged, these lanes did not succeed: {', '.join(failed)}")
        return {}
    # Job logs hold escape sequences, which gh prints only when told to.
    return {lane: _gh("--allow-escape-sequences", f"{path}/jobs/{jobs[lane][1]}/logs")
            for lane in LANES}


def self_test() -> None:
    a = ("2026-01-01T00:00:00Z system/test_a.py::T::test_one PASSED [ 1%]\n"
         "system/test_a.py::test_two[a b-1] SKIPPED (needs x) [ 2%]\n"
         "system/test_a.py::test_two[c] SKIPPED (needs x) [ 3%]\n")
    b = ("test\\system\\system\\test_a.py::T::test_one SKIPPED (y)\n"
         "test\\system\\iis\\test_b.py::test_three FAILED\n")
    files = ["system/test_a.py", "iis/test_b.py"]
    two = "system/test_a.py::test_two"
    assert check({"a": a, "b": b}, files, {}) == [f"{two}: skips in every lane"]
    assert check({"a": a, "b": b}, files, {two: "why"}) == []
    # One parameter that runs is enough.
    assert check({"a": a, "b": b + f"{two}[c] PASSED\n"}, files, {}) == []
    assert check({"a": a, "b": b}, files + ["test_c.py"], {two: "why"}) == [
        "test_c.py: no lane starts this file"]
    assert "runs now" in check({"a": a, "b": b}, files,
                               {two: "why", "iis/test_b.py::test_three": "why"})[0]
    assert check({"a": a, "b": "nothing"}, files, {}) == [
        "no test results in the log of b"]
    assert parse_known(f"# c\n\n{two} the reason\n") == {two: "the reason"}
    with open(os.path.join(SYSTEM, "never_run.txt"), encoding="utf-8") as f:
        for name in parse_known(f.read()):
            path, *test = name.split("::")
            with open(os.path.join(SYSTEM, path), encoding="utf-8") as source:
                text = source.read()
            assert all(part in text for part in test), name
    print("self-test passed")


def main(args: List[str]) -> int:
    if args == ["--self-test"]:
        self_test()
        return 0
    if len(args) == 2 and args[0] == "--run":
        logs = night(args[1])
        if not logs:
            return 0
    elif args and not args[0].startswith("-"):
        logs = {}
        for path in args:
            with open(path, encoding="utf-8", errors="replace") as f:
                logs[path] = f.read()
    else:
        print(__doc__, file=sys.stderr)
        return 2
    files = [folder + name for folder in FOLDERS
             for name in sorted(os.listdir(os.path.join(SYSTEM, folder)))
             if name.startswith("test_") and name.endswith(".py")]
    with open(os.path.join(SYSTEM, "never_run.txt"), encoding="utf-8") as f:
        errors = check(logs, files, parse_known(f.read()))
    for error in errors:
        print(f"::error::{error}")
    if not errors:
        print("every system test runs in at least one lane, or is listed")
    return 1 if errors else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
