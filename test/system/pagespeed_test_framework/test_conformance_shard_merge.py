#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Unit tests for the merge of a sharded HTML cache conformance run
(conformance_shard_merge), on synthetic JUnit files: a correct run passes,
and each way a shard can lose, repeat, misplace or misreport an item, or
leave a stale or foreign file behind, fails it.

Run with: python -m pytest -v test_conformance_shard_merge.py
"""

import os
import xml.etree.ElementTree as ET

import pytest

from pagespeed_test_framework import conformance_shard_merge as merge
from pagespeed_test_framework import daemon_html_conformance as conf

CASES = conf.load_cases()
RUN, ATTEMPT = "4242", "2"
NODE = {"live": "test_live_row", "audit": "test_live_row_mode_audit"}


def _outcomes(port, lane_off=False):
    """{key: (outcome, skip message)} of a correct run on the lane of `port`."""
    kept, _, audit = conf.table_items(CASES, port)
    out = {}
    for kind, rows in (("live", kept), ("audit", audit)):
        for row in rows:
            reason = merge.LANE_OFF_REASON if lane_off else conf.skip_reason(row, port)
            out[(kind, row["id"])] = ("passed", "") if reason is None else ("skipped", reason)
    return out


def _write_xml(path, items, props):
    suites = ET.Element("testsuites")
    suite = ET.SubElement(suites, "testsuite", name="pytest", tests=str(len(items)))
    plist = ET.SubElement(suite, "properties")
    for name, value in props.items():
        ET.SubElement(plist, "property", name=name, value=value)
    for (kind, rid), (outcome, message) in items:
        case = ET.SubElement(suite, "testcase", classname="system.test_daemon_html_conformance",
                             name=f"{NODE[kind]}[{rid}]", time="0.1")
        if outcome == "skipped":
            ET.SubElement(case, "skipped", type="pytest.skip", message=message).text = message
        elif outcome == "failed":
            ET.SubElement(case, "failure", message="assert").text = "assert"
    ET.ElementTree(suites).write(str(path))


def write_run(directory, port, n, lane_off=False, outcomes=None, place=None, props=None):
    """A run of n shards into `directory`. `outcomes` overrides items'
    results; `place` maps a key to the list of shards that report it (the
    assignment by default, [] to drop it); `props` overrides a shard's
    stamp, {k: {name: value}}."""
    kept, _, audit = conf.table_items(CASES, port)
    assignment = conf.shard_rows(kept, audit, n, port)
    results = _outcomes(port, lane_off)
    results.update(outcomes or {})
    per_shard = {k: [] for k in range(1, n + 1)}
    for key, k in assignment.items():
        for s in (place or {}).get(key, [k]):
            per_shard[s].append((key, results[key]))
    for k in range(1, n + 1):
        stamp = {"run_id": RUN, "run_attempt": ATTEMPT, "port": port, "shard": str(k),
                 "shards": str(n),
                 "assignment_sha256": conf.assignment_digest(assignment)}
        stamp.update((props or {}).get(k, {}))
        _write_xml(os.path.join(directory, f"shard-{k}-of-{n}.xml"), per_shard[k], stamp)
        with open(os.path.join(directory, f"shard-{k}.rc"), "w") as f:
            f.write("0\n")
        with open(os.path.join(directory, f"shard-{k}.log"), "w") as f:
            f.write("log\n")
    return assignment


def run(directory, port, n, lane_off=False, env=None):
    return merge.merge(port, n, str(directory), RUN, ATTEMPT, lane_off=lane_off,
                       env={} if env is None else env, cases=CASES)


def first(assignment, kind="live", shard=None):
    return next(key for key, k in sorted(assignment.items())
                if key[0] == kind and (shard is None or k == shard))


@pytest.mark.parametrize("port,n", [("apache", 1), ("apache", 3), ("nginx", 2), ("nginx", 4)])
def test_a_correct_run_passes(tmp_path, port, n):
    write_run(tmp_path, port, n)
    problems, summary = run(tmp_path, port, n)
    assert problems == [], problems
    assert summary[2].startswith(f"HTML cache conformance in {n} shards, assignment sha256 ")


def test_the_summary_is_the_lanes_line(tmp_path):
    for name, port in (("a", "apache"), ("n", "nginx")):
        (tmp_path / name).mkdir()
        write_run(tmp_path / name, port, 3)
    _, apache = run(tmp_path / "a", "apache", 3)
    _, nginx = run(tmp_path / "n", "nginx", 3)
    # The Apache lane keeps 293 rows and leaves 90 out; it skips 24 audit
    # copies. The nginx lane runs all 383 and skips 88, and 37 audit copies.
    assert apache[0] == ("HTML cache conformance on the apache lane: 293 rows, 293 passed, "
                         "0 failed, 0 skipped, 90 for other ports deselected")
    assert apache[1] == ("HTML cache conformance mode audit on the apache lane: 146 copies, "
                         "122 passed, 0 failed, 24 skipped")
    assert nginx[0] == ("HTML cache conformance on the nginx lane: 383 rows, 295 passed, "
                        "0 failed, 88 skipped, 0 for other ports deselected")
    assert nginx[1] == ("HTML cache conformance mode audit on the nginx lane: 146 copies, "
                        "109 passed, 0 failed, 37 skipped")


@pytest.mark.parametrize("kind", ["live", "audit"])
def test_a_missing_item_fails(tmp_path, kind):
    a = write_run(tmp_path, "nginx", 3)
    key = first(a, kind)
    write_run(tmp_path, "nginx", 3, place={key: []})
    problems, _ = run(tmp_path, "nginx", 3)
    assert problems == [f"{kind} {key[1]}: missing (assigned to shard {a[key]})"], problems


@pytest.mark.parametrize("kind", ["live", "audit"])
def test_an_item_twice_fails(tmp_path, kind):
    a = write_run(tmp_path, "apache", 2)
    key = first(a, kind)
    write_run(tmp_path, "apache", 2, place={key: [a[key], a[key]]})
    problems, _ = run(tmp_path, "apache", 2)
    assert problems == [f"{kind} {key[1]}: ran 2 times (shards {a[key]}, {a[key]})"], problems


def test_an_item_in_two_shards_fails(tmp_path):
    a = write_run(tmp_path, "nginx", 2)
    key = first(a, shard=1)
    write_run(tmp_path, "nginx", 2, place={key: [1, 2]})
    problems, _ = run(tmp_path, "nginx", 2)
    assert problems == [f"live {key[1]}: ran 2 times (shards 1, 2)"], problems


@pytest.mark.parametrize("kind", ["live", "audit"])
def test_an_item_in_the_wrong_shard_fails(tmp_path, kind):
    a = write_run(tmp_path, "nginx", 3)
    key = first(a, kind, shard=1)
    write_run(tmp_path, "nginx", 3, place={key: [2]})
    problems, _ = run(tmp_path, "nginx", 3)
    assert problems == [f"{kind} {key[1]}: ran in shard 2, assigned to shard 1"], problems


def test_a_row_the_lane_leaves_out_fails(tmp_path):
    write_run(tmp_path, "apache", 1)
    _, left, _ = conf.table_items(CASES, "apache")
    path = tmp_path / "shard-1-of-1.xml"
    tree = ET.parse(str(path))
    ET.SubElement(tree.getroot().find("testsuite"), "testcase",
                  classname="system.test_daemon_html_conformance",
                  name=f"test_live_row[{left[0]['id']}]")
    tree.write(str(path))
    problems, _ = run(tmp_path, "apache", 1)
    assert problems == [f"live {left[0]['id']}: ran, but is not a live row the lane keeps "
                        "on the apache lane"], problems


def test_another_test_in_a_shard_file_fails(tmp_path):
    write_run(tmp_path, "nginx", 1)
    path = tmp_path / "shard-1-of-1.xml"
    tree = ET.parse(str(path))
    ET.SubElement(tree.getroot().find("testsuite"), "testcase",
                  classname="system.test_other", name="test_live_row[x]")
    tree.write(str(path))
    problems, _ = run(tmp_path, "nginx", 1)
    assert problems == ["shard 1: system.test_other::test_live_row[x] is not an item of the table"]


def test_the_apache_skips_are_exactly_the_audit_copies_for_other_ports(tmp_path):
    kept, _, audit = conf.table_items(CASES, "apache")
    theirs = next(r["id"] for r in audit if conf.skip_reason(r, "apache") is not None)
    ours = next(r["id"] for r in audit if conf.skip_reason(r, "apache") is None)
    write_run(tmp_path, "apache", 2, outcomes={("audit", theirs): ("passed", ""),
                                               ("audit", ours): ("skipped", "something"),
                                               ("live", kept[0]["id"]): ("skipped", "x")})
    problems, _ = run(tmp_path, "apache", 2)
    reason = conf.skip_reason(next(r for r in audit if r["id"] == theirs), "apache")
    assert sorted(problems) == sorted([
        f"audit {theirs}: passed, must be skipped with {reason!r}",
        f"audit {ours}: skipped (something), must pass",
        f"live {kept[0]['id']}: skipped (x), must pass",
    ]), problems


def test_a_skip_with_another_reason_or_a_failure_fails(tmp_path):
    kept, _, _ = conf.table_items(CASES, "nginx")
    theirs = next(r for r in kept if conf.skip_reason(r, "nginx") is not None)
    ours = next(r for r in kept if conf.skip_reason(r, "nginx") is None)
    write_run(tmp_path, "nginx", 2, outcomes={("live", theirs["id"]): ("skipped", "other"),
                                              ("live", ours["id"]): ("failed", "")})
    problems, _ = run(tmp_path, "nginx", 2)
    assert sorted(problems) == sorted([
        f"live {theirs['id']}: skipped (other), must be skipped with "
        f"{conf.skip_reason(theirs, 'nginx')!r}",
        f"live {ours['id']}: failed, must pass",
    ]), problems


def test_an_extra_or_stale_file_fails(tmp_path):
    write_run(tmp_path, "nginx", 4)
    (tmp_path / "shard-9-of-4.xml").write_text("<testsuites/>")
    (tmp_path / ".probe").write_text("")
    problems, _ = run(tmp_path, "nginx", 4)
    assert sorted(problems) == [".probe: not a file of this run's 4 shards",
                                "shard-9-of-4.xml: not a file of this run's 4 shards"], problems


def test_a_run_of_another_shard_count_fails(tmp_path):
    write_run(tmp_path, "nginx", 3)
    problems, _ = run(tmp_path, "nginx", 2)
    assert "shard-1-of-2.xml: missing" in problems, problems
    assert "shard-3.rc: not a file of this run's 2 shards" in problems, problems


@pytest.mark.parametrize("name", ["shard-2.rc", "shard-2.log", "shard-2-of-3.xml"])
def test_a_missing_file_fails(tmp_path, name):
    write_run(tmp_path, "nginx", 3)
    os.remove(tmp_path / name)
    problems, _ = run(tmp_path, "nginx", 3)
    assert f"{name}: missing" in problems, problems


@pytest.mark.parametrize("rc", ["1", "137", "", "0 0"])
def test_a_shard_that_did_not_exit_0_fails(tmp_path, rc):
    write_run(tmp_path, "nginx", 3)
    (tmp_path / "shard-3.rc").write_text(rc)
    problems, _ = run(tmp_path, "nginx", 3)
    assert problems == [f"shard 3: exit status {rc!r}"], problems


@pytest.mark.parametrize("name,value", [("run_id", "4241"),
                                        ("port", "apache"), ("shard", "1"), ("shards", "4")])
def test_a_wrong_stamp_fails(tmp_path, name, value):
    write_run(tmp_path, "nginx", 3, props={2: {name: value}})
    problems, _ = run(tmp_path, "nginx", 3)
    want = {"run_id": RUN, "port": "nginx", "shard": "2", "shards": "3"}[name]
    assert problems == [f"shard 2: stamped {name}={value!r}, want {want!r}"], problems


def test_a_shard_of_an_earlier_attempt_counts(tmp_path):
    write_run(tmp_path, "nginx", 3, props={2: {"run_attempt": "1"}})
    problems, _ = run(tmp_path, "nginx", 3)
    assert not problems, problems


@pytest.mark.parametrize("attempt", ["3", "0", "", "x"])
def test_a_wrong_attempt_fails(tmp_path, attempt):
    write_run(tmp_path, "nginx", 3, props={2: {"run_attempt": attempt}})
    problems, _ = run(tmp_path, "nginx", 3)
    assert problems == [f"shard 2: stamped run_attempt={attempt!r}, want 1 to 2"], problems


def test_a_missing_stamp_fails(tmp_path):
    write_run(tmp_path, "nginx", 2)
    path = tmp_path / "shard-1-of-2.xml"
    tree = ET.parse(str(path))
    props = tree.getroot().find("testsuite").find("properties")
    props.remove(props[0])
    tree.write(str(path))
    problems, _ = run(tmp_path, "nginx", 2)
    assert problems == [f"shard 1: stamped run_id=None, want {RUN!r}"], problems


def test_a_run_of_the_other_port_fails(tmp_path):
    write_run(tmp_path, "apache", 1)
    problems, _ = run(tmp_path, "nginx", 1)
    assert "shard 1: stamped port='apache', want 'nginx'" in problems, problems


@pytest.mark.parametrize("name", ["shard-2.rc", "shard-2.log", "shard-2-of-3.xml"])
@pytest.mark.parametrize("form", ["directory", "dangling symlink"])
def test_an_expected_name_that_is_not_a_regular_file_fails(tmp_path, name, form):
    write_run(tmp_path, "nginx", 3)
    os.remove(tmp_path / name)
    if form == "directory":
        os.mkdir(tmp_path / name)
    else:
        os.symlink(str(tmp_path / "nowhere"), str(tmp_path / name))
    problems, _ = run(tmp_path, "nginx", 3)
    assert f"{name}: not a regular file" in problems, problems


def test_a_testcase_property_is_not_a_stamp(tmp_path):
    write_run(tmp_path, "nginx", 2)
    path = tmp_path / "shard-1-of-2.xml"
    tree = ET.parse(str(path))
    suite = tree.getroot().find("testsuite")
    props = suite.find("properties")
    run_id = next(p for p in props if p.get("name") == "run_id")
    props.remove(run_id)
    case_props = ET.SubElement(suite.find("testcase"), "properties")
    ET.SubElement(case_props, "property", name="run_id", value=RUN)
    tree.write(str(path))
    problems, _ = run(tmp_path, "nginx", 2)
    assert problems == [f"shard 1: stamped run_id=None, want {RUN!r}"], problems


def test_a_non_ascii_exit_status_file_fails(tmp_path):
    write_run(tmp_path, "nginx", 2)
    (tmp_path / "shard-1.rc").write_bytes(b"\xff\xfe0")
    problems, _ = run(tmp_path, "nginx", 2)
    assert len(problems) == 1 and problems[0].startswith(
        "shard 1: exit status file is not ASCII text"), problems


def test_mismatched_digests_fail(tmp_path):
    write_run(tmp_path, "nginx", 3, props={3: {"assignment_sha256": "0" * 64}})
    problems, _ = run(tmp_path, "nginx", 3)
    assert len(problems) == 1 and "assignment digests" in problems[0], problems


def test_an_unreadable_junit_file_fails(tmp_path):
    write_run(tmp_path, "nginx", 2)
    (tmp_path / "shard-2-of-2.xml").write_text("<testsuites>")
    problems, _ = run(tmp_path, "nginx", 2)
    assert any(p.startswith("shard-2-of-2.xml: not a JUnit file") for p in problems), problems
    assert any("missing (assigned to shard 2)" in p for p in problems), problems


def test_partial_fails(tmp_path):
    write_run(tmp_path, "nginx", 2)
    problems, _ = run(tmp_path, "nginx", 2, env={"PAGESPEED_DHC_PARTIAL": "1"})
    assert problems == ["PAGESPEED_DHC_PARTIAL is set: a sharded run is the whole table"]


@pytest.mark.parametrize("port", ["apache", "nginx"])
def test_lane_off_passes_only_when_every_item_skipped_for_that_reason(tmp_path, port):
    write_run(tmp_path, port, 1, lane_off=True)
    problems, summary = run(tmp_path, port, 1, lane_off=True)
    assert problems == [], problems
    assert summary[2].endswith("lane off (every item skipped: no daemon_html_conformance fixture)")
    # The same files without --lane-off: a skip for the missing fixture fails.
    problems, _ = run(tmp_path, port, 1)
    assert problems and all("must" in p for p in problems), problems


def test_lane_off_with_one_item_passed_fails(tmp_path):
    a = write_run(tmp_path, "nginx", 1, lane_off=True)
    key = first(a, "audit")
    write_run(tmp_path, "nginx", 1, lane_off=True, outcomes={key: ("passed", "")})
    problems, _ = run(tmp_path, "nginx", 1, lane_off=True)
    assert problems == [f"audit {key[1]}: passed, must be skipped with "
                        f"{merge.LANE_OFF_REASON!r}"], problems


def test_lane_off_with_another_skip_reason_fails(tmp_path):
    kept, _, _ = conf.table_items(CASES, "nginx")
    theirs = next(r for r in kept if conf.skip_reason(r, "nginx") is not None)
    write_run(tmp_path, "nginx", 1, lane_off=True,
              outcomes={("live", theirs["id"]): ("skipped", conf.skip_reason(theirs, "nginx"))})
    problems, _ = run(tmp_path, "nginx", 1, lane_off=True)
    assert len(problems) == 1 and problems[0].startswith(f"live {theirs['id']}: skipped"), problems


class TestMain:
    def _main(self, tmp_path, *args, env=None):
        old = dict(os.environ)
        try:
            os.environ.pop("PAGESPEED_DHC_PARTIAL", None)
            os.environ.update(env or {})
            return merge.main(list(args))
        finally:
            os.environ.clear()
            os.environ.update(old)

    def test_green(self, tmp_path, capsys):
        write_run(tmp_path, "nginx", 2)
        rc = self._main(tmp_path, "--port", "nginx", "--shards", "2", "--dir", str(tmp_path),
                        "--run-id", RUN, "--attempt", ATTEMPT)
        out = capsys.readouterr().out
        assert rc == 0, out
        assert out.count("HTML cache conformance on the nginx lane: ") == 1, out

    def test_run_id_from_the_environment(self, tmp_path, capsys):
        write_run(tmp_path, "nginx", 2)
        rc = self._main(tmp_path, "--port", "nginx", "--shards", "2", "--dir", str(tmp_path),
                        env={"GITHUB_RUN_ID": RUN, "GITHUB_RUN_ATTEMPT": ATTEMPT})
        assert rc == 0, capsys.readouterr().out

    def test_red(self, tmp_path, capsys):
        write_run(tmp_path, "nginx", 2)
        (tmp_path / "shard-1.rc").write_text("1")
        rc = self._main(tmp_path, "--port", "nginx", "--shards", "2", "--dir", str(tmp_path),
                        "--run-id", RUN, "--attempt", ATTEMPT)
        out = capsys.readouterr().out
        assert rc == 1, out
        assert "shard merge FAILED: 1 problem(s)" in out, out

    @pytest.mark.parametrize("shards", ["", "x", "0", "17", "-1", "2.0"])
    def test_a_bad_shard_count_is_a_usage_error(self, tmp_path, capsys, shards):
        write_run(tmp_path, "nginx", 2)
        rc = self._main(tmp_path, "--port", "nginx", "--shards", shards, "--dir", str(tmp_path),
                        "--run-id", RUN, "--attempt", ATTEMPT)
        assert rc == 2, capsys.readouterr()

    def test_no_run_id_is_a_usage_error(self, tmp_path, capsys):
        rc = self._main(tmp_path, "--port", "nginx", "--shards", "2", "--dir", str(tmp_path),
                        "--attempt", ATTEMPT, env={"GITHUB_RUN_ID": ""})
        assert rc == 2, capsys.readouterr()

    def test_a_missing_dir_is_a_usage_error(self, tmp_path, capsys):
        rc = self._main(tmp_path, "--port", "nginx", "--shards", "2",
                        "--dir", str(tmp_path / "none"), "--run-id", RUN, "--attempt", ATTEMPT)
        assert rc == 2, capsys.readouterr()


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
