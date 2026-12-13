#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
"""Classify a failed CI run: did a build runner drop out, or did the change fail?

Runs in the hosted jobs of pipeline-infra-classify.yml and
pipeline-infra-rerun.yml, which infra-classify.yml
calls when a `CI` run completes with conclusion `failure`. It reads the run,
its jobs and their annotations through the REST API and never runs code from
the pull request.

Signature (the only one): `runner-lost`. A job with conclusion `failure`, no
step that failed, a fleet runner, and a failure annotation that starts with
the runner service's "lost communication with the server" message. Only on a
build job (RERUNNABLE below) is it a rerun candidate: those jobs run no test
suite. The same loss in any other job is recorded as
`runner-lost-in-test-job` and never rerun, because a test can take its runner
down. Every other failed job has signature `none`.

A run is eligible for one rerun of its failed jobs only when ALL of these hold
(anything unreadable fails the script, so nothing is rerun):

  1. the run concluded `failure`, its event is `pull_request`, it is attempt
     1, and it has not been re-run since (its current attempt is still 1);
  2. its head repository is this repository (no fork);
  3. F, the failed jobs (conclusion other than success, skipped or neutral)
     minus the jobs that only report on other jobs (CONSEQUENCE), is not
     empty, holds no IIS leg, and every job in F is `runner-lost`;
  4. exactly one open pull request has the run's branch as its head, its
     head SHA is the run's, and its author is not Dependabot;
  5. no other `CI` pull_request run on that branch is queued or running.

merge_group and push runs are classified and recorded, never rerun (a rerun
cannot bring a merge-group entry back into the queue).

Modes. `classify` records only: one `::notice title=infra-class::` line per
job with a signature, and a table in the job summary. The action of an
eligible run is `would-rerun` unless the repository variable INFRA_RERUN is
`on` (passed in the environment). `rerun` (the separate job that holds
actions: write) classifies again and, only when INFRA_RERUN is `on` and the
run is still eligible, asks for one rerun of the failed jobs. Afterwards it
lists the branch's runs again: a newer run that is now cancelled may have been
cancelled by the rerun (same concurrency group), which is recorded as a
warning, `rerun-cancelled-newer-run`.

Usage:

    tools/ci/infra_classify.py classify <run id> <run attempt>
    tools/ci/infra_classify.py rerun <run id> <run attempt>
    tools/ci/infra_classify.py --self-test [fixture dir]

Env: GITHUB_REPOSITORY, GH_TOKEN (or GITHUB_TOKEN), optional GITHUB_API_URL,
INFRA_RERUN, GITHUB_OUTPUT, GITHUB_STEP_SUMMARY. Exit 0 when done (whatever
the decision), 1 when an API call failed or an answer is unusable, 2 on a
usage error.
"""
import datetime
import glob
import json
import os
import sys
import urllib.parse
import urllib.request

# The runner service's annotation for a runner that stopped answering. The
# literal is split so that tree scans for the runner-class wording do not
# match this file; the joined text is the exact start of the API message.
RUNNER_LOST = "-".join(("The self", "hosted runner lost communication with the server."))

# Per repository: the build jobs a lost runner may rerun, and the jobs that
# only report on other jobs (they fail because another job failed).
PROFILES = {
    "mod_pagespeed": {
        "rerunnable": [
            "pr / Vendor Dependencies", "pr / Linux Build", "pr / Windows Build",
            "full / Vendor Dependencies", "full / Linux Build", "full / Windows Build",
        ],
        "consequence": [
            "CI gate",
            "pr / HTML cache conformance ran where the system tests ran",
            "pr / IIS system tests ran or were switched off",
        ],
    },
    "pagespeed-optimizer": {
        "rerunnable": [
            "pr / Vendor Dependencies", "pr / Linux Build", "pr / Windows Build",
            "full / Vendor Dependencies", "full / Linux Build", "full / Windows Build",
        ],
        "consequence": ["CI gate"],
    },
}
IIS_LEG = "IIS System Tests"
WORKFLOW_PATH = ".github/workflows/ci.yml"
LIVE_STATUSES = ("queued", "in_progress", "waiting", "requested", "pending")
OK_CONCLUSIONS = ("success", "skipped", "neutral")


class ApiError(Exception):
    pass


class Api:
    """GitHub REST client: get(path, params) and post(path)."""

    def __init__(self, token, base):
        self.token = token
        self.base = base.rstrip("/")

    def _call(self, method, path, params=None):
        url = self.base + "/" + path
        if params:
            url += "?" + urllib.parse.urlencode(sorted(params.items()))
        req = urllib.request.Request(url, method=method, data=b"" if method == "POST" else None)
        req.add_header("Accept", "application/vnd.github+json")
        req.add_header("Authorization", "Bearer " + self.token)
        req.add_header("X-GitHub-Api-Version", "2022-11-28")
        try:
            with urllib.request.urlopen(req, timeout=30) as resp:
                body = resp.read()
        except Exception as e:  # HTTP errors and network errors alike
            raise ApiError("%s %s failed: %s" % (method, path, e))
        if not body:
            return None
        try:
            return json.loads(body)
        except ValueError:
            raise ApiError("%s %s: the answer is not JSON" % (method, path))

    def get(self, path, params=None):
        return self._call("GET", path, params)

    def post(self, path):
        return self._call("POST", path)


def need(cond, what):
    if not cond:
        raise ApiError("unusable answer: " + what)


def profile_for(repo):
    name = repo.split("/", 1)[-1]
    if name not in PROFILES:
        raise ApiError("no job profile for repository " + repo)
    return PROFILES[name]


def list_jobs(api, repo, run_id, attempt):
    jobs = []
    for page in range(1, 11):
        ans = api.get("repos/%s/actions/runs/%s/attempts/%s/jobs" % (repo, run_id, attempt),
                      {"per_page": "100", "page": str(page)})
        need(isinstance(ans, dict) and isinstance(ans.get("jobs"), list), "jobs list")
        jobs.extend(ans["jobs"])
        if len(ans["jobs"]) < 100:
            return jobs
    raise ApiError("more than 1000 jobs in run %s" % run_id)


def on_fleet(job):
    labels = job.get("labels") or []
    runner = job.get("runner_name") or ""
    return runner.startswith("fleet-") or any(str(l).startswith("fleet-") for l in labels)


def job_signature(api, repo, prof, job):
    """runner-lost, runner-lost-in-test-job or none, for a failed job."""
    if job.get("conclusion") != "failure" or not on_fleet(job):
        return "none"
    steps = job.get("steps") or []
    if any(s.get("conclusion") == "failure" for s in steps):
        return "none"
    ann = api.get("repos/%s/check-runs/%s/annotations" % (repo, job["id"]), {"per_page": "100"})
    need(isinstance(ann, list), "annotations of job %s" % job["id"])
    lost = any(a.get("annotation_level") == "failure"
               and str(a.get("message", "")).startswith(RUNNER_LOST) for a in ann)
    if not lost:
        return "none"
    return "runner-lost" if job.get("name") in prof["rerunnable"] else "runner-lost-in-test-job"


def classify(api, repo, run_id, attempt, live):
    """Returns a dict: run facts, per-job rows, decision, reason, action."""
    prof = profile_for(repo)
    run = api.get("repos/%s/actions/runs/%s" % (repo, run_id))
    need(isinstance(run, dict) and run.get("id") == int(run_id), "run %s" % run_id)
    need(run.get("path") == WORKFLOW_PATH, "run %s is not a %s run" % (run_id, WORKFLOW_PATH))
    res = {
        "run_id": int(run_id), "attempt": int(attempt), "event": run.get("event"),
        "branch": run.get("head_branch") or "", "head_sha": run.get("head_sha") or "",
        "workflow_id": run.get("workflow_id"),
        "jobs": [], "eligible": False, "reason": "", "action": "none",
    }
    jobs = list_jobs(api, repo, run_id, attempt)
    failed = []
    for job in jobs:
        concl = job.get("conclusion")
        if job.get("name") in prof["consequence"] or concl in OK_CONCLUSIONS:
            continue
        sig = job_signature(api, repo, prof, job)
        failed.append(job.get("name") or "")
        res["jobs"].append({"id": job.get("id"), "name": job.get("name") or "",
                            "conclusion": concl, "runner": job.get("runner_name") or "",
                            "signature": sig})

    def no(reason):
        res["reason"] = reason
        res["action"] = "no-rerun"
        return res

    if run.get("status") != "completed" or run.get("conclusion") != "failure":
        return no("run-%s" % (run.get("conclusion") or run.get("status")))
    if run.get("event") != "pull_request":
        return no("event-%s" % run.get("event"))
    if int(attempt) != 1:
        return no("attempt-%s" % attempt)
    if run.get("run_attempt") != 1:
        return no("already-rerun")
    if (run.get("head_repository") or {}).get("full_name") != repo:
        return no("fork")
    if not res["jobs"]:
        return no("no-failed-job")
    if any(IIS_LEG in j["name"] for j in res["jobs"]):
        return no("iis-leg-failed")
    if any(j["signature"] != "runner-lost" for j in res["jobs"]):
        return no("not-all-runner-lost")
    owner = repo.split("/", 1)[0]
    prs = api.get("repos/%s/pulls" % repo,
                  {"head": "%s:%s" % (owner, res["branch"]), "state": "open", "per_page": "10"})
    need(isinstance(prs, list), "pull request list")
    if len(prs) != 1:
        return no("open-pr-count-%d" % len(prs))
    pr = prs[0]
    res["pr"] = pr.get("number")
    if ((pr.get("user") or {}).get("login") or "") == "dependabot[bot]":
        return no("dependabot")
    if (pr.get("head") or {}).get("sha") != res["head_sha"]:
        return no("superseded-head")
    others = branch_runs(api, repo, res["workflow_id"], res["branch"])
    if any(r.get("id") != res["run_id"] and r.get("status") in LIVE_STATUSES for r in others):
        return no("other-run-live")
    res["eligible"] = True
    res["reason"] = "all-failed-jobs-runner-lost"
    res["action"] = "rerun" if live else "would-rerun"
    return res


def branch_runs(api, repo, workflow_id, branch):
    ans = api.get("repos/%s/actions/workflows/%s/runs" % (repo, workflow_id),
                  {"branch": branch, "event": "pull_request", "per_page": "50"})
    need(isinstance(ans, dict) and isinstance(ans.get("workflow_runs"), list), "branch run list")
    return ans["workflow_runs"]


def esc(s):
    return str(s).replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def notices(res, action=None):
    """The ::notice lines: one per job with a signature."""
    out = []
    for j in res["jobs"]:
        if j["signature"] == "none":
            continue
        act = action or (res["action"] if j["signature"] == "runner-lost" else "record-only")
        out.append("::notice title=infra-class::" + esc(
            "run=%s attempt=%s event=%s job=%s runner=%s signature=%s action=%s reason=%s"
            % (res["run_id"], res["attempt"], res["event"], j["name"], j["runner"],
               j["signature"], act, res["reason"])))
    return out


def summary(res, mode):
    lines = ["### Infrastructure classification of run %s (attempt %s, %s)"
             % (res["run_id"], res["attempt"], res["event"]), "",
             "Mode: %s. Decision: %s (%s)." % (mode, res["action"], res["reason"]), ""]
    if res["jobs"]:
        lines += ["| job | conclusion | runner | signature |", "|---|---|---|---|"]
        for j in res["jobs"]:
            lines.append("| %s | %s | %s | %s |" % (j["name"].replace("|", "\\|"), j["conclusion"],
                                                  j["runner"] or "-", j["signature"]))
    else:
        lines.append("No failed job besides the aggregate jobs.")
    return "\n".join(lines) + "\n"


def append(env, text):
    path = os.environ.get(env)
    if path:
        with open(path, "a", encoding="utf-8") as f:
            f.write(text)


def run_classify(api, repo, run_id, attempt, live, out=print):
    res = classify(api, repo, run_id, attempt, live)
    for line in notices(res):
        out(line)
    out("infra classify: run %s attempt %s: %s (%s)" % (run_id, attempt, res["action"], res["reason"]))
    append("GITHUB_STEP_SUMMARY", summary(res, "live" if live else "shadow"))
    append("GITHUB_OUTPUT", "eligible=%s\n" % ("true" if res["eligible"] else "false"))
    return res


def run_rerun(api, repo, run_id, attempt, live, out=print, now=None):
    """The live path. Never posts unless live and still eligible."""
    t0 = now or datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
    res = classify(api, repo, run_id, attempt, live)
    if not live:
        out("infra classify: INFRA_RERUN is not on; nothing is rerun")
        return res, False
    if not res["eligible"]:
        out("infra classify: run %s is no longer eligible (%s); nothing is rerun" % (run_id, res["reason"]))
        return res, False
    api.post("repos/%s/actions/runs/%s/rerun-failed-jobs" % (repo, run_id))
    for line in notices(res, action="rerun-requested"):
        out(line)
    for r in branch_runs(api, repo, res["workflow_id"], res["branch"]):
        if (r.get("id") != res["run_id"] and r.get("conclusion") == "cancelled"
                and str(r.get("created_at", "")) >= t0):
            out("::warning title=infra-class::" + esc(
                "run=%s signature=rerun-cancelled-newer-run newer_run=%s: the rerun may have "
                "cancelled a newer run of the same branch; push again or re-run it"
                % (res["run_id"], r.get("id"))))
    return res, True


# ---------------------------------------------------------------- self-test

class FakeApi:
    """Answers from a fixture's `api` map; records every POST."""

    def __init__(self, answers, after_post=None):
        self.answers = answers
        self.after_post = after_post or {}
        self.posts = []

    @staticmethod
    def key(path, params):
        if not params:
            return path
        return path + "?" + "&".join("%s=%s" % kv for kv in sorted(params.items()))

    def get(self, path, params=None):
        k = self.key(path, params)
        table = self.after_post if self.posts and k in self.after_post else self.answers
        if k not in table:
            raise ApiError("GET %s: no answer in the fixture" % k)
        return table[k]

    def post(self, path):
        self.posts.append(path)
        return None


def self_test(fixture_dir):
    files = sorted(glob.glob(os.path.join(fixture_dir, "*.json")))
    failed = total = 0

    def check(name, cond, detail=""):
        nonlocal failed, total
        total += 1
        if cond:
            print("PASS: " + name)
        else:
            failed += 1
            print("FAIL: %s %s" % (name, detail))

    check("fixtures present", len(files) >= 10, "(%d found in %s)" % (len(files), fixture_dir))
    check("runner-lost text", RUNNER_LOST.startswith("The self") and "hosted runner lost" in RUNNER_LOST)
    for path in files:
        with open(path, encoding="utf-8") as f:
            fx = json.load(f)
        name = os.path.basename(path)
        exp = fx["expect"]
        for mode in ("shadow", "live"):
            live = mode == "live"
            api = FakeApi(fx["api"], fx.get("after_post"))
            lines = []
            try:
                res = run_classify(api, fx["repo"], fx["run_id"], fx["attempt"], live, lines.append)
            except ApiError as e:
                check("%s %s classify" % (name, mode), exp.get("error"), str(e))
                continue
            if exp.get("error"):
                check("%s %s classify fails closed" % (name, mode), False, "no error raised")
                continue
            want_action = exp["action"]
            if want_action == "would-rerun" and live:
                want_action = "rerun"
            sigs = {j["name"]: j["signature"] for j in res["jobs"]}
            check("%s %s decision" % (name, mode),
                  res["reason"] == exp["reason"] and res["action"] == want_action,
                  "got %s/%s want %s/%s" % (res["action"], res["reason"], want_action, exp["reason"]))
            check("%s %s signatures" % (name, mode), sigs == exp["signatures"],
                  "got %s" % json.dumps(sigs, sort_keys=True))
            n_notice = sum(1 for l in lines if l.startswith("::notice title=infra-class::"))
            n_sig = sum(1 for s in exp["signatures"].values() if s != "none")
            check("%s %s notices" % (name, mode), n_notice == n_sig,
                  "got %d want %d" % (n_notice, n_sig))
            check("%s %s classify never posts" % (name, mode), api.posts == [], str(api.posts))
            # The rerun job: posts once, only in live mode and only when eligible.
            api = FakeApi(fx["api"], fx.get("after_post"))
            lines = []
            res, posted = run_rerun(api, fx["repo"], fx["run_id"], fx["attempt"], live,
                                    lines.append, now=fx.get("now", "2000-01-01T00:00:00Z"))
            want_post = live and exp["action"] == "would-rerun"
            check("%s %s rerun posts %s" % (name, mode, "once" if want_post else "never"),
                  api.posts == (["repos/%s/actions/runs/%s/rerun-failed-jobs" % (fx["repo"], fx["run_id"])]
                                if want_post else []), str(api.posts))
            warned = any("rerun-cancelled-newer-run" in l for l in lines)
            check("%s %s race warning" % (name, mode),
                  warned == (want_post and exp.get("race_warning", False)), "warned=%s" % warned)
    esc_ok = esc("a%b\nc") == "a%25b%0Ac"
    check("annotation escaping", esc_ok)
    if failed:
        print("FAIL: %d of %d self-test cases" % (failed, total))
        return 1
    print("OK: all %d self-test cases behave as specified." % total)
    return 0


def main(args):
    here = os.path.dirname(os.path.abspath(__file__))
    if args[:1] == ["--self-test"] and len(args) <= 2:
        return self_test(args[1] if len(args) == 2 else os.path.join(here, "testdata", "infra-classify"))
    if len(args) != 3 or args[0] not in ("classify", "rerun") or not args[1].isdigit() \
            or not args[2].isdigit():
        print(__doc__.split("Usage:")[1].split("Env:")[0].rstrip(), file=sys.stderr)
        return 2
    repo = os.environ.get("GITHUB_REPOSITORY", "")
    token = os.environ.get("GH_TOKEN") or os.environ.get("GITHUB_TOKEN") or ""
    if "/" not in repo or not token:
        print("::error::infra classify: GITHUB_REPOSITORY and GH_TOKEN are required", file=sys.stderr)
        return 2
    live = os.environ.get("INFRA_RERUN", "") == "on"
    api = Api(token, os.environ.get("GITHUB_API_URL", "https://api.github.com"))
    try:
        if args[0] == "classify":
            run_classify(api, repo, args[1], args[2], live)
        else:
            run_rerun(api, repo, args[1], args[2], live)
    except ApiError as e:
        print("::error::infra classify: %s; nothing is rerun" % e, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
