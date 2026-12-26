#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""The parts of the system tests run every test exactly once, and the check
of the parts together fails when they do not."""

import copy
import json
import os
import pathlib
import subprocess
import sys

import pytest

from pagespeed_test_framework import system_test_parts
from pagespeed_test_framework.pytest_main import run_pytest

_FRAMEWORK_PARENT = str(pathlib.Path(__file__).absolute().parent.parent)
_SWEEP = system_test_parts.IN_EVERY_PART[0]

_FILES = {
    "system/test_a.py": """
import pytest

@pytest.mark.parametrize("i", range(3))
def test_many(i):
    pass

def test_skips():
    pytest.skip("requires port 8080")
""",
    "system/test_b.py": "def test_b():\n    pass\n",
    "system/test_c.py": "class TestC:\n    def test_c(self):\n        pass\n",
    "system/sub/test_d.py": "def test_d():\n    pass\n",
    _SWEEP: "def test_sweep():\n    pass\n",
}
_ENV = {"PAGESPEED_SERVER_TYPE": "apache", "GITHUB_RUN_ID": "7", "GITHUB_RUN_ATTEMPT": "1"}


def _pytest(tree, part, *args, **env):
    env = dict(os.environ, **{**_ENV, "PAGESPEED_SYSTEST_PART": part,
                              "PAGESPEED_SYSTEST_PART_DIR": str(tree), **env})
    env["PYTHONPATH"] = os.pathsep.join([_FRAMEWORK_PARENT] + [p for p in sys.path if p])
    return subprocess.run(
        [sys.executable, "-m", "pytest", "-v", "-p", "no:cacheprovider", "--rootdir", str(tree),
         "-p", "pagespeed_test_framework.system_test_parts", "system/", *args],
        cwd=tree, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        universal_newlines=True, timeout=60)


@pytest.fixture(scope="module")
def tree(tmp_path_factory):
    """The files above, and the results of their three parts."""
    tree = tmp_path_factory.mktemp("tree")
    for name, text in _FILES.items():
        (tree / name).parent.mkdir(parents=True, exist_ok=True)
        (tree / name).write_text(text)
    for k in (1, 2, 3):
        result = _pytest(tree, f"{k}/3")
        assert result.returncode == 0, result.stdout
    return tree


@pytest.fixture
def results(tree, monkeypatch):
    for name, value in _ENV.items():
        monkeypatch.setenv(name, value)
    return {k: json.loads((tree / f"part-{k}-of-3.json").read_text()) for k in (1, 2, 3)}


def _check(results, n=3, files=tuple(_FILES)):
    return system_test_parts.check("apache", n, results, files, {})


def _part_of(results, test):
    return next(k for k, result in results.items() if test in result["tests"])


def test_every_test_runs_once(results):
    assert _check(results) == []
    ran = sorted(name for result in results.values() for name in result["tests"])
    sweep = f"{_SWEEP}::test_sweep"
    assert ran == sorted(results[1]["collected"] + 2 * [sweep])
    assert len(results[1]["collected"]) == 8
    lines = system_test_parts.summary("apache", results, {})
    assert lines[0] == "apache system tests in 3 parts: 7 passed, 1 skipped"


def test_a_file_stays_whole_and_in_order(results):
    k = _part_of(results, "system/test_a.py::test_skips")
    ran = [name for name in results[k]["tests"] if name.startswith("system/test_a.py")]
    assert ran == [f"system/test_a.py::test_many[{i}]" for i in range(3)] + [
        "system/test_a.py::test_skips"]


def _lose_a_test(results):
    k = _part_of(results, "system/test_b.py::test_b")
    del results[k]["tests"]["system/test_b.py::test_b"]


def _run_a_test_in_two_parts(results):
    k = _part_of(results, "system/test_b.py::test_b")
    results[k % 3 + 1]["tests"]["system/test_b.py::test_b"] = {
        "ran": 1, "outcome": "passed", "seconds": 0}


def _move_a_test(results):
    k = _part_of(results, "system/test_b.py::test_b")
    results[k % 3 + 1]["tests"]["system/test_b.py::test_b"] = (
        results[k]["tests"].pop("system/test_b.py::test_b"))


def _run_a_test_twice(results):
    k = _part_of(results, "system/test_b.py::test_b")
    results[k]["tests"]["system/test_b.py::test_b"]["ran"] = 2


def _stop_in_a_test(results):
    k = _part_of(results, "system/test_b.py::test_b")
    results[k]["tests"]["system/test_b.py::test_b"]["outcome"] = ""


def _collect_other_tests(results):
    results[2]["collected"].remove("system/test_b.py::test_b")


def _collect_in_another_order(results):
    results[2]["collected"].reverse()


def _collect_nothing(results):
    for result in results.values():
        result.update(collected=[], tests={})


def _collect_a_test_twice(results):
    for result in results.values():
        result["collected"].append("system/test_b.py::test_b")


def _leave_a_test_out(results):
    results[1]["deselected"].append("system/test_b.py::test_b")


def _skip_the_sweep_in_one_part(results):
    del results[2]["tests"][f"{_SWEEP}::test_sweep"]


def _run_an_unknown_test(results):
    results[1]["tests"]["system/test_b.py::test_x"] = {"ran": 1, "outcome": "passed", "seconds": 0}


@pytest.mark.parametrize("change, message", [
    (_lose_a_test, "system/test_b.py::test_b: ran in parts none"),
    (_run_a_test_in_two_parts, "system/test_b.py::test_b: ran in parts ["),
    (_move_a_test, "system/test_b.py::test_b: ran in parts ["),
    (_run_a_test_twice, "system/test_b.py::test_b: ran in parts ["),
    (_stop_in_a_test, "system/test_b.py::test_b: no outcome in part"),
    (_collect_other_tests, "part 2 collected other tests"),
    (_collect_in_another_order, "part 2 collected other tests, or another order"),
    (_collect_nothing, "no test was collected"),
    (_collect_a_test_twice, "system/test_b.py::test_b: collected 2 times"),
    (_leave_a_test_out, "system/test_b.py::test_b: left out of the run"),
    (_skip_the_sweep_in_one_part, "test_sweep: ran in parts [1, 3], must run once in [1, 2, 3]"),
    (_run_an_unknown_test, "test_x: ran in part [1], but was not collected"),
    (lambda results: results.pop(3), "part 3: no result"),
    (lambda results: results[3].update(part=2), "part 3: its result is for part 2, not 3"),
    (lambda results: results[3].update(parts=2), "part 3: its result is for parts 2, not 3"),
    (lambda results: results[3].update(server="nginx"), "part 3: its result is for server"),
    (lambda results: results[3]["stamp"].update(GITHUB_RUN_ID="6"), "part 3: its result is for stamp"),
])
def test_the_check_fails(results, change, message):
    results = copy.deepcopy(results)
    change(results)
    errors = _check(results)
    assert any(message in error for error in errors), errors


def test_the_check_fails_for_a_file_no_part_collected(results):
    errors = _check(results, files=[*_FILES, "system/test_new.py"])
    assert errors == [f"system/test_new.py: not collected in part {k}" for k in (1, 2, 3)]


def _main(tree, monkeypatch, *args):
    monkeypatch.chdir(tree)
    monkeypatch.setattr(system_test_parts, "_load_times", lambda server: {})
    return system_test_parts.main(
        ["--server", "apache", "--parts", "3", "--dir", str(tree), *args, "system/"])


def test_the_program(tree, results, monkeypatch, capsys):
    assert _main(tree, monkeypatch) == 0
    (tree / "system" / "test_new.py").write_text("")
    try:
        assert _main(tree, monkeypatch) == 1
        assert "::error::system test parts: system/test_new.py: not collected" in capsys.readouterr().out
        assert _main(tree, monkeypatch, "--ignore", "system/test_new.py") == 0
    finally:
        (tree / "system" / "test_new.py").unlink()
    assert _main(tree, monkeypatch, "--ignore", "system/test_gone.py") == 1


def test_the_program_counts_the_skips_of_all_parts(tree, results, monkeypatch, capsys):
    listed = tree / "counts.txt"
    listed.write_text("1 requires port N\n")
    assert _main(tree, monkeypatch, "--skip-counts", str(listed)) == 0
    listed.write_text("1 something else\n")
    assert _main(tree, monkeypatch, "--skip-counts", str(listed)) == 1
    assert "1 cases skipped for a new reason: requires port N" in capsys.readouterr().out


@pytest.mark.parametrize("part, server", [("0/3", "apache"), ("4/3", "apache"), ("1/9", "apache"),
                                          ("", "apache"), ("1/3", "envoy")])
def test_a_wrong_part_does_not_run(tree, tmp_path, part, server):
    result = _pytest(tree, part, PAGESPEED_SERVER_TYPE=server, PAGESPEED_SYSTEST_PART_DIR=str(tmp_path))
    assert result.returncode == pytest.ExitCode.USAGE_ERROR, result.stdout
    assert not list(tmp_path.iterdir())


def test_quiet_and_busy_files_run_in_part_one():
    times = system_test_parts.parse_times(
        "# comment\n9 1 a.py quiet\n8 - b.py busy\n7 1 c.py\n6 1 d.py\n", "apache")
    parts = system_test_parts.divide(["a.py", "b.py", "c.py", "d.py", "e.py", _SWEEP], times, 3)
    assert parts == {"a.py": 1, "b.py": 1, "c.py": 2, "d.py": 3, "e.py": 3}


@pytest.mark.parametrize("line", ["1 a.py", "1 2 a.py slow", "x 2 a.py", "1 2 a.py\n1 2 a.py"])
def test_a_wrong_line_in_the_times(line):
    with pytest.raises(ValueError):
        system_test_parts.parse_times(line, "apache")


def test_the_listed_files_exist():
    """A renamed file would lose its time and its place in part 1."""
    for server in system_test_parts.SERVERS:
        for name in [*system_test_parts._load_times(server), *system_test_parts.IN_EVERY_PART]:
            assert os.path.isfile(os.path.join(_FRAMEWORK_PARENT, name)), name


if __name__ == "__main__":
    run_pytest([__file__, "-v"])
