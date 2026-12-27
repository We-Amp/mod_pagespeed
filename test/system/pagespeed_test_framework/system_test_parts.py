#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Divides the system tests of one server over parts that run side by side.

Each part is a container of its own, with its own server
(tools/ci/systest_parts.sh). A test file is never divided, and the files of a
part run in the order of an undivided run.

As a pytest plugin (`-p pagespeed_test_framework.system_test_parts`):

    PAGESPEED_SYSTEST_PART=k/N       run the k-th of N parts
    PAGESPEED_SYSTEST_PART_DIR=<dir> write part-<k>-of-<N>.json there: what
                                     pytest collected and what ran

As a program, from test/system, after the parts have ended:

    python3 -m pagespeed_test_framework.system_test_parts \\
        --server apache --parts 3 --dir <dir> [--ignore <file>]... \\
        [--skip-counts <file>] <folder>...

It fails unless every test file in the folders was collected and every test
ran exactly once, in the part it belongs to. With --skip-counts it checks the
skipped tests of all parts together as pagespeed_test_framework.skip_counts
does for one run. GITHUB_RUN_ID and GITHUB_RUN_ATTEMPT, when set, must be
those of the parts.

test/system/part_times.txt has the measured time of the slow files, and says
which files need a quiet machine or make it busy: those run in part 1, one
after the other, so a file that measures time never runs beside the busiest
ones. A file that is not listed is still run; its time counts as UNLISTED_S.
"""

import argparse
import collections
import glob
import json
import os
import re
import sys
import time
from typing import Dict, Iterable, List, NamedTuple, Optional, Tuple

import pytest

SERVERS = ("apache", "nginx")
PARTS_MAX = 8
UNLISTED_S = 1.0
_SYSTEM = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TIMES_FILE = os.path.join(_SYSTEM, "part_times.txt")
# This file reads the log of its own server after all other tests, so each
# part runs it, for the server of that part.
IN_EVERY_PART = ("system/test_zz_error_log_leak_sweep.py",)
# On Apache conftest leaves out the rows of this table for other servers.
MAY_DESELECT = "system/test_daemon_html_conformance.py"


class FileTime(NamedTuple):
    seconds: float
    part_one: bool


def parse_times(text: str, server: str) -> Dict[str, FileTime]:
    """The lines `<Apache s> <nginx s> <file> [quiet|busy]`; `-` is not run."""
    times = {}
    for number, line in enumerate(text.splitlines(), 1):
        words = line.split("#")[0].split()
        if not words:
            continue
        if len(words) not in (3, 4) or words[3:] not in ([], ["quiet"], ["busy"]):
            raise ValueError(f"part_times.txt:{number}: {line!r}")
        seconds = words[SERVERS.index(server)]
        if words[2] in times:
            raise ValueError(f"part_times.txt:{number}: {words[2]} is listed twice")
        times[words[2]] = FileTime(0.0 if seconds == "-" else float(seconds), len(words) == 4)
    return times


def divide(files: Iterable[str], times: Dict[str, FileTime], n: int) -> Dict[str, int]:
    """{file: part 1..n}: the quiet and busy files in part 1, the others,
    longest first, each in the part that has the least so far."""
    if not 1 <= n <= PARTS_MAX:
        raise ValueError(f"{n} parts: need 1 to {PARTS_MAX}")
    out, loads = {}, [0.0] * n
    rest = []
    for name in sorted(set(files) - set(IN_EVERY_PART)):
        seconds, part_one = times.get(name, FileTime(UNLISTED_S, False))
        if part_one:
            out[name] = 1
            loads[0] += seconds
        else:
            rest.append((-seconds, name))
    for seconds, name in sorted(rest):
        k = min(range(n), key=lambda i: (loads[i], i))
        out[name] = k + 1
        loads[k] -= seconds
    return out


def parse_part(value: str) -> Tuple[int, int]:
    m = re.fullmatch(r"([1-9])/([1-9])", value)
    if not m or not int(m[1]) <= int(m[2]) <= PARTS_MAX:
        raise ValueError(f"PAGESPEED_SYSTEST_PART={value!r}: need k/N, N at most {PARTS_MAX}")
    return int(m[1]), int(m[2])


def _file(nodeid: str) -> str:
    return nodeid.split("::")[0]


def _stamp() -> Dict[str, str]:
    return {name: os.environ.get(name, "") for name in ("GITHUB_RUN_ID", "GITHUB_RUN_ATTEMPT")}


def _load_times(server: str) -> Dict[str, FileTime]:
    with open(TIMES_FILE, encoding="utf-8") as f:
        return parse_times(f.read(), server)


# --- The plugin ------------------------------------------------------------

_result: dict = {"files": [], "collected": [], "deselected": [], "tests": {}}
_started = time.monotonic()


def pytest_collectreport(report):
    if report.nodeid.endswith(".py") and report.nodeid not in _result["files"]:
        _result["files"].append(report.nodeid)


# Before the hook in conftest: that one checks the conformance table only in
# the part that has it.
@pytest.hookimpl(tryfirst=True)
def pytest_collection_modifyitems(items):
    try:
        k, n = parse_part(os.environ.get("PAGESPEED_SYSTEST_PART", ""))
        server = os.environ.get("PAGESPEED_SERVER_TYPE", "")
        if server not in SERVERS:
            raise ValueError(f"PAGESPEED_SERVER_TYPE={server!r}: need one of {SERVERS}")
        parts = divide({_file(item.nodeid) for item in items}, _load_times(server), n)
    except ValueError as e:
        raise pytest.UsageError(str(e))
    _result.update(server=server, part=k, parts=n, stamp=_stamp(),
                   collected=[item.nodeid for item in items])
    items[:] = [item for item in items if parts.get(_file(item.nodeid), k) == k]


def pytest_deselected(items):
    _result["deselected"] += [item.nodeid for item in items]


def pytest_report_collectionfinish(items):
    if "part" not in _result:
        return None
    return (f"part {_result['part']} of {_result['parts']}: {len(items)} of "
            f"{len(_result['collected'])} tests")


def pytest_runtest_logreport(report):
    test = _result["tests"].setdefault(report.nodeid, {"ran": 0, "outcome": "", "seconds": 0.0})
    test["seconds"] = round(test["seconds"] + report.duration, 3)
    if report.when == "setup":
        test["ran"] += 1
    if report.failed:
        test["outcome"] = "failed"
    elif report.skipped and test["outcome"] != "failed":
        test["outcome"] = "xfailed" if hasattr(report, "wasxfail") else "skipped"
        if test["outcome"] == "skipped":
            from pagespeed_test_framework import skip_counts

            longrepr = report.longrepr
            test["reason"] = skip_counts.normalize(
                longrepr[2] if isinstance(longrepr, tuple) else str(longrepr))
    elif report.when == "call" and not test["outcome"]:
        test["outcome"] = "passed"


def _peak_mib() -> Optional[int]:
    """The most memory this container has used, its file cache included, where
    the kernel says so."""
    try:
        with open("/sys/fs/cgroup/memory.peak", encoding="ascii") as f:
            return int(f.read()) >> 20
    except (OSError, ValueError):
        return None


def pytest_sessionfinish(session):
    directory = os.environ.get("PAGESPEED_SYSTEST_PART_DIR")
    if not directory or session.config.getoption("collectonly") or "part" not in _result:
        return
    _result.update(seconds=round(time.monotonic() - _started), peak_mib=_peak_mib())
    path = os.path.join(directory, part_file(_result["part"], _result["parts"]))
    with open(path + ".partial", "w", encoding="utf-8") as f:
        json.dump(_result, f)
    os.rename(path + ".partial", path)


# --- The check of all parts together ----------------------------------------

def part_file(k: int, n: int) -> str:
    return f"part-{k}-of-{n}.json"


def files_on_disk(folders: Iterable[str]) -> List[str]:
    return sorted(os.path.normpath(path) for folder in folders
                  for path in glob.glob(os.path.join(folder, "**", "test_*.py"), recursive=True))


def check(server: str, n: int, results: Dict[int, dict], on_disk: Iterable[str],
          times: Dict[str, FileTime]) -> List[str]:
    """What is wrong with the results {part: contents of its file}."""
    errors = [f"part {k}: no result" for k in range(1, n + 1) if k not in results]
    for k, result in sorted(results.items()):
        want = {"server": server, "part": k, "parts": n, "stamp": _stamp()}
        errors += [f"part {k}: its result is for {name} {result.get(name)!r}, not {value!r}"
                   for name, value in want.items() if result.get(name) != value]
    if errors:
        return errors
    first = results[1]
    for k in range(2, n + 1):
        if results[k]["collected"] != first["collected"]:
            other = set(results[k]["collected"]) ^ set(first["collected"])
            errors.append(f"part {k} collected other tests, or another order, than part 1: "
                          f"{sorted(other)[:5]}")
    for k, result in sorted(results.items()):
        errors += [f"{name}: not collected in part {k}"
                   for name in sorted(set(on_disk) - set(result["files"]))]
    for name, count in collections.Counter(first["collected"]).items():
        if count > 1:
            errors.append(f"{name}: collected {count} times")
    if not first["collected"]:
        errors.append("no test was collected")
    if errors:
        return errors

    collected = set(first["collected"])
    deselected = {name for result in results.values() for name in result["deselected"]}
    errors += [f"{name}: left out of the run" for name in sorted(deselected)
               if _file(name) != MAY_DESELECT]
    parts = divide(map(_file, collected), times, n)
    ran: Dict[str, List[int]] = {name: [] for name in collected - deselected}
    for k, result in sorted(results.items()):
        for name, test in result["tests"].items():
            ran.setdefault(name, []).extend([k] * test["ran"])
            if not test["outcome"]:
                errors.append(f"{name}: no outcome in part {k}")
    for name, where in sorted(ran.items()):
        if name not in collected:
            errors.append(f"{name}: ran in part {where}, but was not collected")
            continue
        file = _file(name)
        want = list(range(1, n + 1)) if file in IN_EVERY_PART else [parts[file]]
        if where != want:
            errors.append(f"{name}: ran in parts {where or 'none'}, must run once in {want}")
    return errors


def summary(server: str, results: Dict[int, dict], times: Dict[str, FileTime]) -> List[str]:
    lines = []
    parts = divide({_file(name) for r in results.values() for name in r["collected"]},
                   times, len(results))
    for k, result in sorted(results.items()):
        outcomes = collections.Counter(test["outcome"] for test in result["tests"].values())
        planned = sum(times.get(name, FileTime(UNLISTED_S, False)).seconds
                      for name, part in parts.items() if part == k)
        peak = result.get("peak_mib")
        memory = f"; at most {peak} MiB with the file cache" if peak else ""
        lines.append(f"part {k}: {_words(outcomes)} in {result['seconds']} s, "
                     f"planned {planned:.0f} s{memory}")
    total = collections.Counter(test["outcome"] for test in _tests(results).values())
    return [f"{server} system tests in {len(results)} parts: {_words(total)}"] + lines


def _tests(results: Dict[int, dict]) -> Dict[str, dict]:
    """The tests of all parts; of one that every part runs, a failed run first."""
    tests: Dict[str, dict] = {}
    for result in results.values():
        for name, test in result["tests"].items():
            if name not in tests or test["outcome"] == "failed":
                tests[name] = test
    return tests


def _words(outcomes: Dict[str, int]) -> str:
    return ", ".join(f"{count} {name}" for name, count in sorted(outcomes.items()))


def main(argv: List[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--server", required=True, choices=SERVERS)
    parser.add_argument("--parts", required=True, type=int, choices=range(1, PARTS_MAX + 1))
    parser.add_argument("--dir", required=True)
    parser.add_argument("--ignore", action="append", default=[])
    parser.add_argument("--skip-counts")
    parser.add_argument("folders", nargs="+")
    args = parser.parse_args(argv)

    on_disk = files_on_disk(args.folders)
    errors = [f"--ignore {name}: no such test file" for name in args.ignore if name not in on_disk]
    results = {}
    for k in range(1, args.parts + 1):
        try:
            with open(os.path.join(args.dir, part_file(k, args.parts)), encoding="utf-8") as f:
                results[k] = json.load(f)
        except FileNotFoundError:
            pass
    times = _load_times(args.server)
    errors += check(args.server, args.parts, results, set(on_disk) - set(args.ignore), times)
    if len(results) == args.parts:
        print("\n".join(summary(args.server, results, times)))
        if args.skip_counts:
            from pagespeed_test_framework import skip_counts

            skips = collections.Counter(test["reason"] for test in _tests(results).values()
                                        if test["outcome"] == "skipped")
            with open(args.skip_counts, encoding="utf-8") as f:
                wrong = skip_counts.compare(skips, skip_counts.parse(f.read()))
            if wrong:
                errors += wrong
                print(f"The counts of this run, for {args.skip_counts}:")
                print("\n".join(f"{count} {reason}" for reason, count in sorted(skips.items())))
    for error in errors:
        print(f"::error::system test parts: {error}")
    if errors:
        return 1
    print("every test file was collected, and every test ran exactly once")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
