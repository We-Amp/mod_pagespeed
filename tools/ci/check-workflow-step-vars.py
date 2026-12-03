#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Static checks of the shell in a workflow's `run:` steps.

    check-workflow-step-vars.py WORKFLOW JOB [JOB...]
    check-workflow-step-vars.py --self-test

For each named job:
  1. every `run: |` body parses (`bash -n`, with each `${{ ... }}`
     expression replaced by a placeholder word);
  2. every `${NAME}` the body reads without a default (`${NAME:-...}` and
     `${NAME-...}` are fine) is defined where the step can see it: the
     workflow's, the job's or the step's `env:`, an earlier step of the job
     that writes `NAME=` to $GITHUB_ENV, an assignment, `export`, `read`,
     `local` or `for` in the same body, a `-e NAME` handed to a container,
     or a variable the runner sets (GITHUB_*, RUNNER_*, HOME, PATH, ...).
A misspelled or never-defined variable fails a step under `set -u` every
time it runs, which no YAML or action linter reports.

Exits 1 and names each problem when a check fails. Standard library only;
the workflow is read by indentation, the way the tier workflows are laid
out.
"""

import re
import subprocess
import sys
import tempfile

RUNNER_VARS = {
    "HOME", "PATH", "PWD", "USER", "SHELL", "CI", "TMPDIR", "LANG", "OLDPWD",
    "PIPESTATUS", "RANDOM", "SECONDS", "BASH_SOURCE", "LINENO", "IFS", "UID",
    "EUID", "HOSTNAME", "OPTARG", "OPTIND", "REPLY",
}
RUNNER_PREFIXES = ("GITHUB_", "RUNNER_", "ACTIONS_", "ImageOS", "ImageVersion")

REF = re.compile(r"\$\{(#?)([A-Za-z_][A-Za-z0-9_]*)([^}]*)\}")
ASSIGN = re.compile(r"(?:^|[\s;&|(`])(?:export\s+|local\s+|declare\s+(?:-\w+\s+)*|readonly\s+)?([A-Za-z_][A-Za-z0-9_]*)(?:\[[^\]]*\])?\+?=")
FOR = re.compile(r"\bfor\s+([A-Za-z_][A-Za-z0-9_]*)\s+in\b")
FOR_C = re.compile(r"\bfor\s*\(\(\s*([A-Za-z_][A-Za-z0-9_]*)")
# An option argument never starts with "-", so each token reads one way
# only (no backtracking blow-up on a long run of flags).
READ = re.compile(r"\bread\s+(?:-[a-zA-Z]+\s+(?:[^\s-]\S*\s+)?)*([A-Za-z_][A-Za-z0-9_ ]*)")
DOCKER_E = re.compile(r"-e\s+\"?([A-Za-z_][A-Za-z0-9_]*)\b")
EXPORT = re.compile(r"\bexport\s+([A-Za-z_][A-Za-z0-9_]*)")
GITHUB_ENV = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)=[^\n]*>>\s*\"?\$GITHUB_ENV")
EXPR = re.compile(r"\$\{\{.*?\}\}")


def env_keys(lines, start, indent):
    """Keys of the `env:` mapping at lines[start] (indented by indent)."""
    keys = set()
    i = start + 1
    while i < len(lines):
        line = lines[i]
        if line.strip() and not line.startswith(" " * (indent + 2)):
            break
        m = re.match(r"\s+([A-Za-z_][A-Za-z0-9_]*):", line)
        if m and len(line) - len(line.lstrip()) == indent + 2:
            keys.add(m.group(1))
        i += 1
    return keys


def parse(path):
    """{job: (job env, [(step name, step env, run body)])} and workflow env."""
    lines = open(path, encoding="utf-8").read().split("\n")
    wf_env = set()
    jobs = {}
    job = None
    i = 0
    in_jobs = False
    while i < len(lines):
        line = lines[i]
        if line.startswith("env:"):
            wf_env |= env_keys(lines, i, 0)
        if line.startswith("jobs:"):
            in_jobs = True
        m = re.match(r"^  ([A-Za-z0-9_-]+):\s*$", line)
        if in_jobs and m:
            job = m.group(1)
            jobs[job] = [set(), []]
        elif job and re.match(r"^    env:\s*$", line):
            jobs[job][0] |= env_keys(lines, i, 4)
        elif job and re.match(r"^      - ", line):
            name = line.strip()
            jobs[job][1].append([name, set(), None])
        elif job and jobs[job][1] and re.match(r"^        env:\s*$", line):
            jobs[job][1][-1][1] |= env_keys(lines, i, 8)
        elif job and jobs[job][1] and re.match(r"^        run: \|", line):
            body = []
            i += 1
            while i < len(lines) and (not lines[i].strip() or lines[i].startswith(" " * 10)):
                body.append(lines[i][10:])
                i += 1
            jobs[job][1][-1][2] = "\n".join(body)
            continue
        elif job and jobs[job][1] and re.match(r"^        run: \S", line):
            jobs[job][1][-1][2] = line.split("run:", 1)[1].strip()
        i += 1
    return wf_env, jobs


SOURCE = re.compile(r"(?:^|[\s;&|])(?:source|\.)\s+\"?(?:\$\{?GITHUB_WORKSPACE\}?/)?(tools/[A-Za-z0-9_./-]+)")
OPTIONAL = re.compile(r"\$\{([A-Za-z_][A-Za-z0-9_]*):?-")


def defined_in(body, root="."):
    names = set()
    # A variable the body tests with a default (`${NAME:-}`) is one it knows
    # may be unset (a runner environment setting); later plain uses count.
    names |= {m.group(1) for m in OPTIONAL.finditer(body)}
    # Names a sourced repository script assigns.
    for m in SOURCE.finditer(body):
        try:
            sourced = open(f"{root}/{m.group(1)}", encoding="utf-8").read()
        except OSError:
            continue
        names |= {a.group(1) for a in ASSIGN.finditer(sourced)}
    for rx in (ASSIGN, FOR, FOR_C, DOCKER_E, EXPORT):
        names |= {m.group(1) for m in rx.finditer(body)}
    for m in READ.finditer(body):
        names |= set(m.group(1).split())
    return names


def check(path, wanted):
    wf_env, jobs = parse(path)
    problems = []
    for job in wanted:
        if job not in jobs:
            problems.append(f"{path}: no job {job}")
            continue
        job_env, steps = jobs[job]
        from_github_env = set()
        for name, step_env, body in steps:
            if body is None:
                continue
            script = EXPR.sub("EXPR", body)
            with tempfile.NamedTemporaryFile("w", suffix=".sh") as f:
                f.write(script)
                f.flush()
                r = subprocess.run(["bash", "-n", f.name], capture_output=True, text=True)
            if r.returncode != 0:
                problems.append(f"{path}: job {job}, step {name}: does not parse: {r.stderr.strip()}")
            visible = wf_env | job_env | step_env | from_github_env | defined_in(script)
            for m in REF.finditer(script):
                var, rest = m.group(2), m.group(3)
                if m.group(1) or re.match(r"^:?[-=?+]", rest):
                    continue  # ${#VAR}, or a default/alternative given
                if var in visible or var in RUNNER_VARS or var.startswith(RUNNER_PREFIXES):
                    continue
                if var.isdigit():
                    continue
                msg = f"{path}: job {job}, step {name}: ${{{var}}} is never defined"
                if msg not in problems:
                    problems.append(msg)
            from_github_env |= {m.group(1) for m in GITHUB_ENV.finditer(script)}
    return problems


SELF_TEST = """\
name: t
env:
  WF_VAR: x
jobs:
  good:
    runs-on: ubuntu-24.04
    env:
      JOB_VAR: y
    steps:
      - name: one
        run: |
          set -u
          echo "${WF_VAR} ${JOB_VAR} ${GITHUB_SHA} ${MAYBE:-z}"
          echo "LATER=1" >> "$GITHUB_ENV"
          for f in a b; do echo "${f}"; done
          x=1; echo "${x}"
      - name: two
        env:
          STEP_VAR: s
        run: |
          echo "${LATER} ${STEP_VAR} ${{ github.sha }}"
  bad:
    runs-on: ubuntu-24.04
    env:
      URL_FUZZ_ARCH: x64
    steps:
      - name: typo
        run: |
          set -u
          echo "${URL_FUZZ_x64}"
      - name: broken
        run: |
          if [ x ]; then
            echo missing fi
"""


def self_test():
    with tempfile.NamedTemporaryFile("w", suffix=".yml") as f:
        f.write(SELF_TEST)
        f.flush()
        good = check(f.name, ["good"])
        bad = check(f.name, ["bad"])
    fails = 0
    if good:
        print("FAIL: a clean job reported:", good)
        fails += 1
    if not any("URL_FUZZ_x64" in p for p in bad):
        print("FAIL: the undefined variable was not reported:", bad)
        fails += 1
    if not any("does not parse" in p for p in bad):
        print("FAIL: the syntax error was not reported:", bad)
        fails += 1
    if fails:
        return 1
    print("check-workflow-step-vars self-test: all checks passed")
    return 0


def main(argv):
    if argv[1:] == ["--self-test"]:
        return self_test()
    if len(argv) < 3:
        print(__doc__, file=sys.stderr)
        return 2
    problems = check(argv[1], argv[2:])
    for p in problems:
        print(p)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
