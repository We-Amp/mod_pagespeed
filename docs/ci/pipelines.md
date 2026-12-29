<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->

# CI pipelines

This repository's CI is split into thin **caller** workflows and
**reusable** workflows. Jobs that need a lot of CPU run on a fleet of build
runners that are reachable only through this repository's reusable workflows
at `refs/heads/master` (and `refs/heads/ci-dev`). A pull request therefore
cannot put its own workflow code on one of those runners: whatever it
changes in `.github/workflows/`, the jobs that reach them are the ones
already on `master`.

The pipeline is being moved over in steps. This document describes the
shape and the tooling; the sections on tiers and required checks say which
jobs exist today.

## Tools a step runs from the checkout

A pull request runs the pipeline at `master` but checks out its own commit,
so a branch cut before a tool was added (or before its command line changed)
does not have the tool the pipeline calls. A step of a master pipeline that
executes a script from the checkout must therefore tolerate such a branch: it
takes the tool through `tools/ci/with-default-branch-tool.sh` (bash; pass
`--prefer-default` when an older copy exists but takes different arguments) or
`tools/ci/Get-DefaultBranchTool.ps1` (PowerShell). They use the checkout's
copy when there is one, otherwise fetch `master` and use its copy (with the
files beside it), and fail closed when neither has it. The helper may itself
be missing from an old branch, so the step first fetches it from `master` with
a few inline lines; copy them from an existing step. A tool that inspects the
checkout must be pointed at it explicitly (`assemble.py --lint --repo-root "$PWD"`),
since a fetched copy lives under `$RUNNER_TEMP`.

## Tiers

| Tier | Workflow | Runs on | Holds |
|---|---|---|---|
| PR | `pipeline-pr.yml`, called by `ci.yml` | every pull request and push to `master` | the hosted checks: the guards group (test placement, pytest exit status, the system-test framework's own unit tests, bazelrc language flags, `git_repository` vendoring, the release-note gate, legacy docs, console drift (advisory), the SBOM, notices and VEX gates with a grype scan), the blocking and the report-only dependency scans, the admin console bundle build (see "Admin console bundle"), the browser and console tests, the repository signing key guard, the serf removal guard, the C++ CVE completeness gate and per-pull-request snapshot scan, and the plan half of the upgrade rehearsal; and the build runner legs listed under "Jobs of the PR tier" below. |
| Full | `pipeline-full.yml`, called by `ci.yml` and `nightly.yml` | push to `master` (unless `FULL_TIER_TRIGGER` is `nightly`), `workflow_dispatch` with `full: true`, a pull request labelled `ci:full`, the scheduled nightly, or a nightly `workflow_dispatch` with `full_tier: true` | its own vendor and Linux x64 build; the sanitizers (ASan with UBSan, TSan); the Apache and nginx system tests; the Windows build of the IIS module, the Windows ASan unit tests and the Windows Application Verifier run; the Linux arm64 build, unit tests and system tests on hosted arm64 runners; the sidecar native pair for x64 and arm64 (path-filtered). See "The full tier" |
| Nightly | `pipeline-nightly.yml`, called by `nightly.yml` (which also calls the full tier) | 04:17 UTC and `workflow_dispatch` | the sanitizer stress rigs (Apache, nginx, IIS), the offline rebuild of both server modules from the vendored tree with no network, the Apache daemon lane, the shared-cache check, the nginx protocol matrix, the full-tree lint, the four fuzz lanes, the SELinux policy load check, the upgrade from the archived 1.13 release, the IIS Application Verifier matrix, the NVD scan and the nightly dependency scan (see "The nightly tier") |
| Release | `pipeline-release-module.yml`, called by `release.yml` | a pushed tag `module-v*`, or `workflow_dispatch` with a tag and `dry_run` | the module release lane: build, package, smoke, the Windows installer, the release gates and validation, ending in one run artifact with the asset set, `SHA256SUMS` and `manifest.json`; a real run also signs and creates the release, in hosted jobs of the `release` environment. A dry run signs nothing and uses no secret. See `docs/ci/release.md` |
| Sweep | `pipeline-sweep.yml`, called by `sweep-queued.yml` | hourly and on dispatch | cancels runs that wait for a runner nobody serves (see "The queued-run sweep") |
| Infra classify | `pipeline-infra-classify.yml` and `pipeline-infra-rerun.yml`, called by `infra-classify.yml` | every `CI` run that completes with `failure` (`workflow_run`) | records failed jobs whose build runner was lost; one rerun of such a pull request run only while `INFRA_RERUN` is `on` (see "Infrastructure failure classification") |
| Tidy sweep | `pipeline-tidy-sweep.yml`, called by `tidy-sweep.yml` | on dispatch | one clang-tidy check full-tree with `-fix`, or a census of several checks with `fix` off; uploads the patch and the log as artifacts |

The license audit (Apache RAT), the public-tree hygiene gate, the workflow-shape
gate and the CI tooling self-tests run inline in `ci.yml`, on hosted runners.

The parity guard of the former pipeline is not carried over: the corpus it
compared against is not part of this repository.

The `ci:full` label is read when a pull request run starts (open, push,
reopen). After adding the label, push or re-run the workflow to get the full
tier.

### Jobs of the PR tier

| Job | Class | Needs | What it does |
|---|---|---|---|
| `changes` | hosted | | path filters (see below) and the fleet scope (see "CI_SCOPE: the fleet scope of the PR tier") |
| `guards`, `blocking-dep-scan`, `dep-scan`, `browser-js-tests`, `regen-js-diff` | hosted | | the hosted checks |
| `console-bundle` | hosted | | builds the admin console bundle from source with the fixed stamp `source` and uploads it as the `console-bundle` artifact (see "Admin console bundle"); about a minute |
| `console-tests` | hosted | `console-bundle` | the console's unit tests, type check and mocked Playwright suite, against this run's `console-bundle` |
| `signing-key`, `serf-removed`, `cpp-cve-completeness`, `cpp-cve-snapshot-scan`, `upgrade-rehearsal-plan` | hosted | `changes` | the path-filtered hosted checks |
| `selinux-policy` | hosted | `changes` | `SELinux policy module loads on EL9` (`tools/ci/check_selinux_policy_loads.sh`): compiles the optimizer daemon's policy module in the dev image with the package build's own recipe (`install/rpm/selinux/build_policy.sh`), installs it into an `almalinux:9` targeted policy store with `semodule -n -i`, and fails when it does not load or a path of the daemon gets the wrong label. Does the same for EL8 and EL10, compiled on those releases as their packages are. Runs on a pull request when the `selinux` filter fires (`install/rpm/selinux/`, `install/rpm/build.sh`, `docker/`, the check script and this pipeline) and on a dispatch, never on a push: the dev image is not published to a registry, so the hosted runner builds it cold. The nightly tier runs the same check every night |
| `sidecar-tests` | hosted | `changes` | the xunit suite of the ASP.NET Core sidecar (`aspnetcore/`) under .NET 8 and .NET 10 (path-filtered, see "The sidecar native pair") |
| `upgrade-rehearsal` | hosted | `upgrade-rehearsal-plan` | previous release to the version under test, per distro, in a booted systemd container (hosted because it needs a privileged container, which a build runner never runs); reads the public release assets only. Three more legs start from the archived 1.13.35.2 release (Apache on Ubuntu and EL9, nginx on Ubuntu 22.04) and run the migration guide's own commands: its steps, its rollback, its steps again (`install/upgrade_test/google_1_13.sh`). They download the old package and library from Google on every run, pinned by sha256, and build the old nginx module in the job. When a download fails after its retries, the leg ends green as `NOT RUN`, with a warning and a line in the job summary; on a dispatch (the run before a release) and in the nightly it fails. A file with another checksum always fails. The version under test is the optimizer pin's, from the release `module-v<version>`; a missing release fails the plan. Only a version newer than every published release, the one being cut, is replaced by the newest published one, with a `NOT TESTED` warning (`tools/ci/upgrade_rehearsal_version.py`) |
| `lock-check` | hosted | | the Bazel module lock is current and the resolved versions match the pins. Read-only, with no stored credentials, because it runs the tree's code in every event including merge groups; a stale lock goes to `lock-push` as an artifact. The Bazel repository cache rides `actions/cache` between runs (the repo contents cache stays off), so a transient download error from a module host does not fail the check. Archives are still verified against their integrity hashes, so a corrupt cached entry fails the job hard; the remedy is deleting the cache (`gh cache delete` on the keys with the `bzlmod-repo-` prefix) |
| `lock-push` | hosted | `lock-check` | commits a stale lock to the branch of a same-repository pull request (or a branch dispatch). Holds the only write token of the pipeline, never runs for a merge group or a fork, and runs none of the tree's code |
| `vendor` | `fleet-heavy` | `changes` | vendors the dependencies and asserts that every registry file `MODULE.bazel.lock` pins is in the repository cache; publishes the tarball (hub channel) or caches `vendor/` (cache channel), and saves `vendor/` to `actions/cache` on a miss on every channel. Runs only when the fleet scope is on (`needs.changes.outputs.fleet`), so a push the merge queue already proved can skip every build runner leg |
| `linux-build` | `fleet-heavy` | `changes`, `vendor`, `console-bundle` | builds both server modules and the test targets in the dev image, checks the modules' symbols, uploads the `ci-artifacts-linux-x64` bundle |
| `linux-unit-tests` | `fleet-heavy` | `changes`, `vendor`, `console-bundle` | unit tests against throw-away Redis and memcached containers. Starts beside `linux-build`, not after it: it uses none of that job's outputs and builds its own test tree |
| `linux-unit-tests-gurl` | `fleet-heavy` | `changes`, `vendor`, `console-bundle` | the Linux unit suite (the targets `linux-unit-tests` runs) with GoogleUrl on googleurl, the previous URL parser (`--//pagespeed/kernel/http:url_backend=gurl`), which source builds can still select; the default build, and so `linux-unit-tests`, uses ada. Runs until googleurl is removed. It does not run `//test/pagespeed/iis/...`, and the Windows unit tests build the default parser, so the googleurl expectations of the IIS in-place agreement tests (`in_place_on_gurl` in `iis_inplace_url_agreement_test.cc`) no longer run in any leg |
| `lint` | `fleet-heavy` | `changes`, `vendor` | clang-tidy and clang-format, both limited to the files the pull request changes (and, for a header, the `.cc` files that include it directly) |
| `js-minify-corpus` | hosted | `changes`, `vendor` | JS minifier oracles and goldens freshness gate. Restores `vendor/` from `actions/cache` (see "Short checks on hosted runners") |
| `html-parse-corpus` | hosted | `changes`, `vendor` | HTML parse goldens freshness gate. Restores `vendor/` from `actions/cache` (see "Short checks on hosted runners") |
| `fuzz-smoke` | `fleet-heavy` | `changes`, `vendor` | CSS, HTML, rule-pack and JS fuzz harnesses: deterministic replay plus 60 s libFuzzer runs (path-filtered); libFuzzer output goes to a log, and units and logs are uploaded only encrypted with age to `tools/ci/fuzz-evidence-recipient.txt` |
| `nginx-sys-tests` | `fleet-light` | `changes`, `linux-build` | the nginx system tests (`test/system/run_nginx_tests.sh` on `automatic/`, `system/` and `nginx/`, without the HTML cache conformance table, which `nginx-conformance` runs) against the module from the `ci-artifacts-linux-x64` bundle, x64 only, in parts that run side by side (see "System tests in parts"), as in the full tier's job (container and diagnostics names carry a `pr` prefix so the two tiers cannot collide in one run, and a job tag, `sys` or `conf`, so concurrent jobs do not remove each other's containers). Runs only when the `nginx_sys` path filter fires: `pagespeed/nginx/`, `test/pagespeed/nginx/`, `test/system/nginx/`, `pagespeed/system/`, the test sets and fixtures both runners use (`test/system/automatic/`, `test/system/system/`, `test/system/pagespeed_test_framework/`, `test/system/daemon_html/`, `conftest.py`, `pytest.ini`, `requirements.txt`, `install/mod_pagespeed_test/`, `install/mod_pagespeed_example/`, `install/do_not_modify/`), the nginx run script, `test/system/nginx_secondary_vhosts.conf.in`, the lane filter module (`test/system/nginx_lane_filter/`), the diagnostics collector, `tools/ci/systest_parts.sh` and `test/system/part_times.txt`. Skipped otherwise, and with `linux-build` when the fleet scope skips the build runner legs. Runs on the merge queue as well as on the pull request. The optimizer daemon lane is required on build runners: an `Optimizer lane` step builds (or reuses) the worker and client library at the commit `test/system/optimizer-test-pin.json` names in a container of its own (`test/system/optimizer_lane.sh`) and hands that build read-only to the test container. Hosted runners leave the daemon lane out and say so in a `NOT TESTED` warning. A fork pull request runs it on a hosted runner with a cold dev image build (degraded mode, not yet exercised) |
| `apache-sys-tests` | `fleet-light-native` | `changes`, `linux-build` | the same for the Apache module (`test/system/run_system_tests.sh` on `automatic/` and `system/`, without the HTML cache conformance table, which `apache-conformance` runs), with the same `pr` prefix and job tag (`sys` or `conf`) in its container and diagnostics names. Runs only when the `apache_sys` path filter fires: `pagespeed/apache/`, `test/pagespeed/apache/`, `pagespeed/system/`, the test sets and fixtures both runners use (`test/system/automatic/`, `test/system/system/`, `test/system/pagespeed_test_framework/`, `test/system/daemon_html/`, `conftest.py`, `pytest.ini`, `requirements.txt`, `install/mod_pagespeed_test/`, `install/mod_pagespeed_example/`, `install/do_not_modify/`), `install/debug.conf.template`, the Apache run script, `test/system/setup_apache_test.sh`, the external origin it serves (`test/system/external_origin/`), the diagnostics collector, `tools/ci/systest_parts.sh` and `test/system/part_times.txt` |
| `nginx-conformance` | `fleet-light` | `changes`, `linux-build` | the nginx HTML cache conformance table (`system/test_daemon_html_conformance.py`), with the same path filter, `needs` and runner route as `nginx-sys-tests`, so the two run or skip together. A `Shard count` step (`tools/ci/slot-budget.sh`) sets N = min(3, available memory / 1024 MB, available CPUs), at least 1; each shard gets an equal share of the runner's CPU and memory as `--cpus` and `--memory`. Without a CPU or memory limit, one uncapped container runs. 1024 MB is about twice the measured peak of the whole table in one container (548 MB). N shard containers then run at once, each the system-test container with `PAGESPEED_DHC_SHARD=k/N`, in its own network namespace with its own server, worker and origins. The shards write `shard-<k>-of-<N>.xml`, `shard-<k>.rc` and `shard-<k>.log` into `_systest-logs/conformance/<port>-<run id>-<attempt>/` (`nginx-...` here), which must not exist before the job and is checked writable by a probe container first. `pagespeed_test_framework.conformance_shard_merge` then runs in the dev image (also after a red or timed-out shard step, but not when a setup step failed before the shards started) and fails unless the shards together ran every live row and audit copy exactly once, in its assigned shard, with the outcomes the lane allows; a build runner requires `PAGESPEED_DAEMON_LANE=require`, and so does a hosted runner when the run carries the full tier (it then builds the optimizer lane itself). On a hosted runner outside the full tier the lane is left out: the merge takes `--lane-off`, requires every item skipped for the missing lane fixture, and the job warns `NOT TESTED` and sets its output `tested` to false. Every shard's log and exit status are printed under the same condition; on failure the per-shard diagnostics tarballs and the shard directory are uploaded. The job's timeout is 90 minutes, which leaves room for the optimizer lane build |
| `apache-conformance-halves` | `fleet-light-native` | `changes`, `linux-build` | the Apache HTML cache conformance table, with the same path filter, `needs` and runner route as `apache-sys-tests`, in six shards: a matrix of two jobs (`Apache HTML cache conformance, half 1` and `half 2`) runs shards 1 to 3 and 4 to 6. Each half runs its shards as `nginx-conformance` does, with the same files, lane-off rule, logs, diagnostics and 90-minute timeout; its container and diagnostics names carry the job tag `conf` (`ci-conf-pr-apache-...`) and the half or shard. The `Shards at once` step sets how many run at the same time: min(3, available memory / 1600 MB, available CPUs), at least 1; one at a time without a CPU or memory limit. 1600 MB is about twice the peak of one Apache shard container in a local run. Each half uploads its shard files as the artifact `apache-conformance-shards-<run id>-h<half>` |
| `apache-conformance` | hosted | `apache-conformance-halves` | `Apache HTML cache conformance (changed port)`: downloads the shard files of both halves and runs the merge (`conformance_shard_merge --port apache --shards 6`), so a row that did not run exactly once fails here. Also fails unless both halves succeeded. After a rerun of the failed jobs, a half that was green keeps its shards of the earlier attempt. Skipped only when the halves were skipped. Sets the output `tested` |
| `conformance-ran-check` | hosted | `apache-sys-tests`, `apache-conformance`, `nginx-sys-tests`, `nginx-conformance` | `HTML cache conformance ran where the system tests ran` (`tools/ci/conformance_ran_check.sh`, `APACHE_SPLIT=true`): for each port, fails when the system-test job passed and the conformance job did not, or when only one of the two ran or skipped. A conformance job that passed without running a row gives a `NOT TESTED` warning, and fails this check when the run carries the full tier |
| `windows-build` | `fleet-windows` (`windows-2022` for forks and hosted-routed merge groups) | `changes`, `vendor`, `console-bundle` | builds the IIS module with clang-cl, uploads the `ci-artifacts-win-x64` bundle |
| `windows-unit-tests` | `fleet-windows` (`windows-2022` for forks and hosted-routed merge groups) | `changes`, `vendor`, `windows-build`, `console-bundle` | Windows unit tests. Before `bazel test` it removes every test runfiles tree in the runner's output base (`tools/ci/Remove-StaleToolRunfiles.ps1`, always master's copy): on Windows Bazel fills those trees with copies and does not rebuild one whose manifest is unchanged, so a persistent output base otherwise runs an earlier job's test binary. The job fails when Bazel does not report its output base, because nothing can be removed then. The `CI_WIN_TEST_RESULTS_EPOCH` test environment value keys the cached test results; bump it when cached Windows results must not be reused |
| `iis-sys-tests` | `fleet-iis`, no hosted side | `changes`, `windows-build`, `windows-unit-tests` | the IIS system tests against the module from the `windows-build` bundle, on the host's full IIS, with an optimizer worker running beside it, built from the commit `test/system/optimizer-test-pin.json` names (`tools/ci/Build-OptimizerPin.ps1`: once per host, pin and recipe, then reused after its checksums, commit file, owner and ACL are checked; the C API version of its client library is logged; loopback management API behind a per-run token; an extra site, with its own file cache directory and a one-hour client cache lifetime, gets `DaemonSocketPath` and `DaemonVolumePath`; the job waits until it answers, and its base URL is exported as `PAGESPEED_IIS_DAEMON_SITE_URL`. The main site keeps classic in-place optimization. Nothing sends requests to the extra site until the full purge test is changed to use that URL, and that test skips until the pinned optimizer carries the purge fixes; a pinned build that cannot be provided fails the job; the worker volume is emptied at each start). Skipped (not failed) for fork and Dependabot pull requests, for a merge group routed to hosted runners, while `FLEET_ENABLED` is `false` and while `FLEET_IIS_ENABLED` is not `true`, and when the `iis` path filter finds no IIS-relevant change; carries the "only" guard below |
| `iis-sys-tests-retry` | `fleet-iis`, no hosted side | `changes`, `windows-build`, `windows-unit-tests`, `iis-sys-tests` | runs only when `iis-sys-tests` failed for a reason of the host (see "IIS infrastructure failures"): two legs, `IIS System Tests (retry 1)` and `(retry 2)`; the leg that lands on the runner that just failed holds it until the other has a runner, so the tests run once more on a different one. Skipped otherwise |
| `fleet-off-notice` | hosted | | runs only while `FLEET_ENABLED` is `false` and says what the switch changed |
| `fleet-only-skip-check` | hosted | `windows-build`, `windows-unit-tests`, `iis-sys-tests` | fails when `iis-sys-tests` was skipped for none of the allowed reasons (switch off, fork or Dependabot, a merge group routed to hosted runners, `FLEET_IIS_ENABLED` not `true`, the `iis` path filter false, a failed prerequisite) |

Application Verifier and the other IIS lanes that run longer belong to the
later tiers. `iis-sys-tests` clears stale verifier settings before the run and
again afterwards, arms Windows Error Reporting full dumps for the worker, and
on a failure ships an evidence artifact that includes this run's staged
crash dumps. It blanks the guest password for the whole job.

### System tests in parts

`tools/ci/systest_parts.sh` runs the Apache and nginx system tests of the PR
tier and the full tier, arm64 included, in up to three containers at once on
the runner of the job. Each container has its own server, worker and network,
and runs its part of the test files (`PAGESPEED_SYSTEST_PART=k/N`); a file is
never divided.

- **How many.** N = min(3, CPUs, memory / 1600 MB), at least 1. Each part gets
  an equal share of the memory (`--memory`). Part 1 may use all the CPUs, and
  the others, which mostly wait, half of them together (`--cpus`). On a build runner
  that is the share of its host that the runner has (`tools/ci/slot-budget.sh`),
  on a hosted runner the whole machine with a quarter of the memory left free.
- **Which files.** `test/system/part_times.txt` has the measured time of the
  slow files. The files marked `quiet` (they fail on a slow machine) and `busy`
  (they keep several CPUs busy) all run in part 1, one after the other; the
  others are spread so that the parts take equally long. A new file needs no
  entry.
- **Nothing lost.** The step `Print the logs and check that every test ran
  once` fails unless every `test_*.py` was collected, all parts collected the
  same tests, and each test ran exactly once in its part
  (`pagespeed_test_framework/system_test_parts.py`). Only
  `test_zz_error_log_leak_sweep.py` runs in every part: it reads the error log
  of its own server. The full nginx run compares the skipped cases of all
  parts together with `test/system/nginx/skip_counts.txt`.
- **Nothing left behind.** The full nginx run must leave no new files in the
  checkout. The parts share it, so that is checked once, after all of them.
- **Order.** The files of a part keep the order of an undivided run. The Apache
  and nginx daemon lanes of the nightly tier run undivided, so every night the
  whole suite also runs in one piece.
- **An older branch** without `system_test_parts.py` runs its tests undivided.

To repeat a part locally, add `-p pagespeed_test_framework.system_test_parts`
to the run script's arguments and set `PAGESPEED_SYSTEST_PART`.

### Release gates on the `fleet-hyperv` class

Two reusable workflows hold the jobs that need a Hyper-V guest. They are not
part of the pull request tier: the release lane calls them after the hosted
job that builds the installer and the cPanel packages, and a gate failure
stops the release.

| Workflow | Job | Inputs | What it does |
|---|---|---|---|
| `gate-iis-msi-upgrade.yml` | `iis-msi-upgrade-test` | `msi_artifact`, `old_msi_artifact` (optional), `release_tag` | restores a clean IIS guest checkpoint, installs the MSI (a clean install, or an upgrade over the older MSI), smoke-tests and uninstalls it. A missing guest, name or password fails the gate |
| `gate-cpanel-smoke.yml` | `cpanel-smoke` | `os`, `rpm_artifact`, `release_tag` | restores a clean cPanel guest checkpoint for one operating system, installs the package and smoke-tests it over ssh. Skips with a warning when that operating system has no guest yet. A prerelease tag is tested like a release |

Both declare one output, `ran`: the string `true` only when the test step
actually executed (it passed or failed), and `false` on every other path (a
missing guest or checkpoint, an early exit, a cancelled or
failed earlier step). The release lane requires `ran == 'true'` from each gate
in a real run and treats a missing output as `false`, so a skip can never
count as a pass.

Both use the "only" guard and read their guest names and the guest password
from the runner environment (`docs/ci/runner-environment.md`); neither holds a
secret or a write token. The MSI is built on a hosted runner and handed over
as an artifact, so the fleet host never holds a signing key.

The `CI gate` in `ci.yml` consumes only the result of the whole `pr` call, so a
job added here is covered without touching the gate.

On the Linux legs the Bazel disk cache lives in a per-runner directory under
the runner's home, mounted at `/cache` (empty on a hosted runner). Containers
run as the runner's own user with `HOME` and `USER` set, so nothing root-owned
lands in the checkout (the system-test jobs use uid 1000 and hand it the
workspace when the runner itself is root); no job logs in to a registry. Every Linux job that
checks out a tree starts with a step that makes `vendor/` writable again,
because a previous run's vendored toolchain files are read-only and would stop
the checkout's cleanup on a persistent runner.

Each of those caches is pruned at the start of the job that uses it
(`tools/ci/prune-bazel-disk-cache.sh`: entries older than 7 days go, then the
oldest until `ac/` and `cas/` fit in 12G). Bazel's own disk cache collection
never runs there, because a step's container ends right after its last Bazel
command.

The per-runner Bazel repository cache of the nightly `envoy-filter` job is
pruned the same way at the start of that job
(`tools/ci/prune-bazel-repository-cache.sh`: files under
`content_addressable/` older than 30 days go, then the oldest until the rest
fit in 8G). On Bazel 9 the cache also holds `contents/`, whole unpacked
repository trees. Bazel garbage-collects those only after its server has idled,
which this job's throwaway container never reaches, so the same prune handles
them by whole top-level entry, never file by file: an entry is aged by its
newest `*.recorded_inputs` file (else its directory's own mtime), entries older
than 30 days go, and the 8G cap, shared with `content_addressable/`, removes
whole entries oldest first. Either directory may be absent.

### Path-filtered hosted guards

The `changes` job diffs a pull request against its base and publishes one
boolean per filter (`signing_key`, `serf`, `cve`, `upgrade`, `fuzz`, `iis`, `sidecar`, `nginx_sys`, `apache_sys`, `selinux`). The jobs that only
matter when their inputs change run when their filter is true, and are skipped
otherwise; outside a pull request every filter is true, except `selinux`, which is false on a push (the nightly tier runs that check) and true on a dispatch. The aggregate gate
treats a skipped job as fine. A build runner job that depends on a filter
narrows its guard as described under "The guard and the kill switch".

### The sidecar native pair

The ASP.NET Core sidecar (`WeAmp.PageSpeed.Sidecar`, source in `aspnetcore/`)
ships a native pair per architecture: an nginx, the `ngx_pagespeed_module.so`
built against exactly that nginx, and the `pagespeed-nginx-launch` shim.
`tools/ci/release_sidecar.sh` builds and checks it, and the module release lane
uses the same script for the pair it releases (`docs/ci/release.md`).

- **Build base and compatibility floor.** The pair is built by the focal recipe
  of `install/nginx/build_module_in_container.sh` in the focal toolchain image:
  the Ubuntu 20.04 image pinned by digest (`FOCAL_IMAGE` in the script) with
  GCC 13 and clang 18 installed once, named by digest in
  `install/nginx/toolchain-images.lock` (see "Toolchain images" in
  `docs/ci/release.md`). Its glibc 2.31 is the
  compatibility floor of the sidecar, with libstdc++ linked statically. The
  matched nginx is built against PCRE2 10.49 (`PCRE2_VERSION` in the recipe,
  compiled from the sha256-pinned upstream tarball, bumped with the nginx pin)
  and links it statically, so the pair needs no PCRE library on the host. It is
  tested on Debian 11, 12 and 13 and Ubuntu 26.04; Enterprise Linux and Amazon
  Linux are not supported. (`libcrypt.so.1` is `libcrypt1` on
  Debian and Ubuntu.) Ubuntu 20.04 is past
  its standard support (May 2025); it is only the build base, and nothing of
  it ships beyond what the glibc 2.31 floor implies. Moving to a newer base
  raises the floor and drops the hosts below it, so it is a support decision,
  not an image refresh. The image digest is updated deliberately, together
  with this paragraph if the base changes.
- **Gates.** The module exports only the nginx module symbols and links no
  OpenSSL; nginx and the shim link no OpenSSL; none of the three needs
  libstdc++, a PCRE library of the host or a glibc above 2.31. The pair then loads, serves and optimizes in
  Debian 11, 12 and 13 and Ubuntu 26.04 containers (`test/package-test/check-sidecar-pair.sh`:
  `X-Page-Speed` carries the version of the tree, no `X-PageSpeed-Warn`; the shim starts nginx for an
  app that is process 1 and not for one that is gone), is
  stripped (debug files kept apart), and goes through the gate and the smoke
  again.
- **Tests.** The xunit suite of `aspnetcore/` runs under .NET 8 and .NET 10 in
  pinned SDK containers, as the runner user, with a locked restore (the test
  project's `packages.lock.json` and `packages.net10.lock.json`). With the
  pair, the pair is placed next to the test assembly and
  `PAGESPEED_SIDECAR_REQUIRE_LIVE_NGINX=1` makes the live nginx tests
  (`InverseModeIntegrationTests`) fail instead of skip when the pair is
  missing. Every test must pass, none may be skipped, and at least
  `SIDECAR_MIN_TESTS` (201, the size of the suite) must run per framework.
  Because a live test without nginx returns early and passes, the pass count
  alone cannot show the live tests ran: each live test writes
  `live-nginx: <path>` to its output, and the script requires every
  `InverseModeIntegrationTests` result, at least `SIDECAR_LIVE_TESTS` (8), to
  have passed with the path of the bundled nginx. `live-guard` is the
  negative control: required and without a pair, all of them must fail.
  Raise the two numbers when tests are added.
- **In the PR tier.** `sidecar-tests` (hosted, no pair) runs the suite and
  `live-guard` on every pull request that touches the `sidecar` filter:
  `aspnetcore/`, the recipe, the launch shim, the symbol gates, the pair smoke
  and the script itself, and on every push to `master`.
- **In the full tier.** `sidecar-pair` and `sidecar-pair-arm64` build the
  pair and run the whole sequence (`release_sidecar.sh check`) once per merge,
  after it, not in the pull request or the merge queue. The build is cold by
  design (the recipe uses no Bazel disk cache, so that every object of the
  module is materialized), which is why it is path-filtered: the full tier's
  hosted `changes` job publishes `sidecar_pair` from the same paths (with
  `pipeline-full.yml` in place of `pipeline-pr.yml`). On a push to `master` it
  compares a cumulative range: from the head of the most recent push run of `CI`
  on `master` in which this job, `full / Detect changed paths (full tier)`,
  succeeded and whose head is an ancestor of the pushed commit
  (`tools/ci/push_range_base.sh --require-job`, which reads the Actions runs
  and jobs API with `actions: read`) to the pushed commit. A push run that
  skipped the full tier (see "The full tier") or was cancelled before the job
  ran leaves its range to the next push. `github.event.before`
  is not the base, because a newer push cancels an older pending run and
  `before` then names a range nobody examined. When the API fails, answers
  nothing usable or no candidate is an ancestor, the filter counts everything as
  changed and builds the pair; the log shows the reason and, as a shadow, what
  the `before` range would have said. On a pull
  request labelled `ci:full` the pull request against its base, and a
  `workflow_dispatch` (the release candidate run) and the scheduled nightly
  always build the pair. With
  `FLEET_ENABLED` `false` the x64 leg runs on a hosted runner, and on a build
  runner it keeps to the slot's CPU and memory budget (`CI_SLOT_CPUS`,
  `CI_SLOT_MEM_GB`). The nightly calls the full tier, so the pair is built
  every night; there is no separate weekly sidecar lane.

## The shape

| Kind | Triggers | Holds | Example |
|---|---|---|---|
| Caller | `pull_request`, `push`, `schedule`, `workflow_dispatch` | triggers, `concurrency`, `permissions`, jobs that only `uses:` a reusable workflow `@master` or `@ci-dev`, and at most an aggregate gate job on a hosted label | `ci.yml`, `ci-dev.yml`, `nightly.yml`, `sweep-queued.yml`, `release.yml` |
| Reusable | `workflow_call` only | every job, with its `runs-on` | `pipeline-pr.yml`, `pipeline-nightly.yml`, `pipeline-sweep.yml`, `pipeline-release-module.yml` |

Rules that follow from the shape:

- Concurrency groups live in the callers. A group inside a called workflow
  evaluates the caller's context and can collide or deadlock.
- A caller never names a build-runner label. The aggregate gate job
  (`CI gate`) runs inline because it reads `needs.*.result`, which a called
  workflow cannot see; it is pinned to a hosted label.
- Reusable workflows declare `permissions: contents: read`. A job that needs
  more asks for it on the job, and anything that writes to GitHub (issues,
  releases, comments) runs on a hosted runner fed by an artifact, never on a
  build runner (see "Report jobs" below). A called workflow can narrow the
  permissions its caller grants but never widen them, so a caller whose
  workflow has a report job grants `issues: write` on the job that calls it.
- No secret and no write token is ever available to a job that can run on a
  build runner.
- Jobs pass files to each other with `actions/upload-artifact` and
  `actions/download-artifact`, or `actions/cache`, never through a path on a
  particular machine. A runner-local fast path is allowed only through the
  runner-environment contract (`docs/ci/runner-environment.md`).

## Runner routing

A job that is meant for the build runners chooses its runner from the event,
never from inputs. A pull request from a fork, or from Dependabot, runs on a
GitHub-hosted runner; everything else runs on a runner class label. The
expression, copied verbatim into every such job:

```yaml
runs-on: ${{ (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) && 'ubuntu-latest' || 'fleet-heavy' }}
```

The class is one of `fleet-heavy`, `fleet-heavy-fast`, `fleet-light`, `fleet-light-native`,
`fleet-windows`, `fleet-iis`, `fleet-hyperv`. Windows jobs use `windows-2022` as the hosted
side. A job that needs a full IIS installation or a Hyper-V guest has no
hosted side and uses the "only" guard below.

| Class | Hosts |
|---|---|
| `fleet-heavy-fast` | a subset of the heavy runners that also carries `fleet-heavy`. The long sanitizer jobs of the full and nightly tiers (`linux-asan`, `linux-tsan`, `apache-asan-stress`, `nginx-asan-stress`) run here; the pull request tier does not use it |
| `fleet-light-native` | a light runner on native Linux (not a virtualized Linux guest); every such runner also carries `fleet-light`. The Apache system-test jobs (`apache-sys-tests` in the PR and full tiers, `apache-conformance-halves`) run here: each Apache test reloads the server, and in a virtualized guest that made every test about three times slower and the timed waits time out |
| `fleet-iis` | a Windows host with the IIS role, Application Verifier and the sanitizer runtime; runs the IIS system tests and the sanitizer and Application Verifier jobs, and can have more than one host |
| `fleet-hyperv` | a Windows host with the Hyper-V role and the test guests with their clean checkpoints; runs the installer-upgrade and cPanel release gates |

### The kill switch

`FLEET_ENABLED` is a repository variable. Unset or `true` means the build
runners are in use; `false` is the kill switch.

The PR, full and nightly tiers use the switch routing expression, copied
verbatim into every job that has a hosted twin. It sends the job to the hosted
side for a fork or Dependabot pull request and also while the switch is off:

```yaml
runs-on: ${{ (vars.FLEET_ENABLED == 'false' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]'))) && 'ubuntu-latest' || 'fleet-heavy' }}
```

In `pipeline-pr.yml` the expression has one more term, so a merge group that
holds a fork or Dependabot pull request also runs hosted (see "Merge-queue
runs"):

```yaml
runs-on: ${{ (vars.FLEET_ENABLED == 'false' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) || needs.changes.outputs.route != 'fleet') && 'ubuntu-latest' || (github.event_name == 'merge_group' && 'fleet-heavy-mq' || 'fleet-heavy') }}
```

In a merge group, a `fleet-heavy` job takes the priority label `fleet-heavy-mq`
instead. Every build runner that carries `fleet-heavy` also carries `fleet-heavy-mq`,
and a subset of them carries only `fleet-heavy-mq`, so merge-queue runs are not
held up by the pull request tiers.

Such a job carries no `if:` guard (it always runs, on one side or the other),
except a path filter alone (`needs.changes.outputs.<name> == 'true'`). Jobs
with no hosted twin keep the plain routing expression and a guard whose
`FLEET_ENABLED` term is `!= 'false'`: they are skipped, not failed, while the
switch is off, and a `fleet-off-notice` job in each tier says so in an
annotation and the job summary.

To flip it: Settings, Secrets and variables, Actions, Variables, set
`FLEET_ENABLED` to `false` (or `gh variable set FLEET_ENABLED --body false
-R We-Amp/<repo>`); set it back to `true` to go back (do not delete it: the release lanes and the IIS gates still test for `true`). It is read when
a run starts, so re-run a run that began before the change. The hosted legs
run without the hub and the remote cache and are slower; the IIS system
tests, Application Verifier lanes and the privileged stress rigs are skipped,
and the CI gate accepts those skips because the switch is off
(`fleet-only-skip-check` fails any other skip of the IIS system tests).

The release lane does not use the switch routing expression. It keeps the
plain routing expression, the original guards (`FLEET_ENABLED == 'true'`) and
its hosted twins, so an unset variable still sends a release to the hosted
twins and never degrades silently; see "Hosted twins and joins".

#### The plain guards

A job routed by the plain expression (the release lane, and the jobs without a
hosted twin) carries one of these guards, verbatim, as its `if:`:

```yaml
if: ${{ vars.FLEET_ENABLED == 'true' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}
```

While the variable is unset (or anything but `true`), these jobs are skipped
for same-repository events and still run on hosted runners for fork and
Dependabot pull requests, which need no build runner. Clearing it is the kill
switch for the release lane's build jobs, which then run their hosted twins.

`FLEET_IIS_ENABLED` is a second repository variable for the jobs of the
`fleet-iis` and `fleet-hyperv` classes, which have no hosted twin. Each of them also requires it to
be `true`, so they are skipped (not queued) until a runner of the class is
registered; the `CI gate` accepts the skipped result, and a real module
release fails closed at `validate` while the gates are skipped.

Three more guards exist for jobs that cannot fall back to a hosted runner, and
the gate accepts exactly these four. **Only** is for a job that mounts the
container socket, runs privileged containers or needs a real Linux or Windows
host: a fork or Dependabot pull request skips it.

```yaml
if: ${{ vars.FLEET_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}
```

**Dispatch only** is for a manual lane; a dispatch is never a fork pull
request.

```yaml
if: ${{ github.event_name == 'workflow_dispatch' && vars.FLEET_ENABLED == 'true' }}
```

**fleet-iis** is for a job routed to the `fleet-iis` or `fleet-hyperv` class,
which has no hosted twin: the fleet-only guard plus the `FLEET_IIS_ENABLED` term. The gate
requires it, and no other guard, on every job routed to that class.

```yaml
if: ${{ vars.FLEET_ENABLED == 'true' && vars.FLEET_IIS_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}
```

The PR, full and nightly tiers use the **only** and **fleet-iis** guards with
the first term written `vars.FLEET_ENABLED != 'false'` (unset means on); the
gate accepts both spellings.

A job that needs more conditions (for example a path filter) appends them
together with a matching gate rule; the gate rejects any routed job whose
`if:` is not exactly one of the four guards, or the first one narrowed by
`&& needs.changes.outputs.<name> == 'true'`. A job that runs on a hosted label
only (hosted arm64, report jobs, the checks that need nothing special)
carries no guard.

### Degraded mode on hosted runners

A job routed by the expression must also work on a hosted runner: no hub, no
remote cache, no host paths. Anything host-specific is read from the runner
environment (`docs/ci/runner-environment.md`) and used only when set. When
none of it is set the job runs slower, and never fails for that reason.

### Short checks on hosted runners

`js-minify-corpus` and `html-parse-corpus` are short, need no host-specific
facility and run on a hosted runner (`ubuntu-24.04`) in every run, not only
for fork and Dependabot pull requests. Their `runs-on` is the plain hosted
label, so they do not read the route and the kill switch does not move them.
They still `need` `vendor`. The `vendor` job saves `vendor/` to
`actions/cache` on a miss whatever its distribution channel is: on the hub
channel it only looks the key up (nothing is downloaded), vendors fresh and
publishes the tarball as before. A hosted job restores the tree under the key
that hashes the dependency manifest (`fail-on-cache-miss`); a job on a build
runner keeps using the hub channel and skips the cache steps
(`runner.environment` tells the two apart). When the entry is missing (for
example evicted after a long wait before a re-run of the failed jobs) the
hosted job fails; re-run the whole workflow then.

### Hosted twins and joins

A release lane must not stop when the kill switch is off, so each of its build
runner jobs has a hosted twin with the same steps (`<job>-hosted`, carrying
`if: ${{ vars.FLEET_ENABLED != 'true' }}`). Exactly one of the pair runs. The
`if:` of a build runner job is the guard alone, so such a job cannot name the
result of the job it depends on; a small hosted `<name>-ready` job joins the
pair (it succeeds when one of the two legs did) and the dependent jobs `need`
the join. GitHub skips a job when any ancestor job was skipped, so those
dependents state their status check themselves: a build runner job's `if:` is
`${{ !cancelled() && needs.<job>.result == 'success' && (<fleet guard>) }}`
(the workflow-shape gate accepts that form; in the module release lane the prefix may also hold `needs.adopt.outputs.adopted != 'true'`, which skips the job in a run that adopts a candidate), a hosted one omits the guard. Steps shared by the two jobs, and by an arm64 job, are written once
with a YAML anchor.

## Artifacts

Jobs pass files through `actions/upload-artifact` and
`actions/download-artifact`. Artifact names are unique within a workflow run,
and the caller runs several tiers in one run, so each tier prefixes its
names: the PR tier uses none, the full tier `full-`, the nightly tier
`nightly-`. A build bundle is the directory `.ci-artifacts` (binaries,
`metadata.json`, `checksums.sha256`); a consumer downloads it to a directory
and hands the parent to `tools/ci/stage-artifacts.sh`, which validates it
(`tools/ci/validate-local-bundle.sh`). The vendored dependency tarball is
published with `tools/ci/publish-vendor-tarball.sh` and fetched with
`tools/ci/extract-vendor-tarball.sh`, which verifies it and fails loudly with
the `[vendor-tarball-unavailable]` marker when it is gone. Retention is three
days for bundles and evidence. The release lane names its artifacts for what
they are instead of by tier: `asset-*` hold release files, and the others
(`tree`, `stock-el8`, `testdata-*`, `debug-*`, `unsigned-windows`) are inputs of
later jobs (`docs/ci/release.md`).

## Admin console bundle

Bazel embeds `pagespeed/system/console/admin_console.html`, the single-file
Vite build of the admin console, as a plain file (a `data2c` genrule), so no
node runs inside Bazel. CI builds that file from source on every run instead
of trusting the committed copy:

- **The build.** The hosted `console-bundle` job of each tier (artifact
  `console-bundle` in the PR tier, `full-console-bundle` and
  `nightly-console-bundle` in the others) sets up the exact node version of
  `pagespeed/system/console/.nvmrc` and the pnpm version of the console's
  `packageManager` field (corepack), materializes the canonical product
  facts as the `guards` job does, and runs
  `pagespeed/system/console/build.sh` with `CONSOLE_VERSION_STAMP=source`
  (dependencies installed with `--frozen-lockfile`). It then runs
  `check-no-drift.sh --require-fresh` on its own output and uploads the
  bundle, its srchash and the commit it was built from. It needs no secret
  and runs the same for a fork pull request. It takes about a minute, in
  parallel with `vendor`, so the build runner legs, which wait for both,
  start no later than before unless `vendor` finishes first (a cache-channel
  run with a vendor cache hit).
- **The consumers.** Every job that builds something that embeds the
  console, or loads it in a browser, lists the bundle job in its `needs:`,
  downloads the artifact and puts it in place of the committed copy before
  Bazel or Playwright reads it: `tools/ci/apply-console-bundle.sh` on Linux,
  which refuses a bundle whose srchash is not the source hash of the tree
  being built, and an inline PowerShell step on Windows, which refuses a
  bundle built from another commit. A missing artifact fails the job (the
  download step fails, and a failed bundle job skips its consumers). The
  step runs after the vendored workspace is in place, on the hub channel
  (the tarball carries the committed copy) and the cache channel alike. In
  the PR tier these are `console-tests`, `linux-build`, `linux-unit-tests`,
  `linux-unit-tests-gurl`, `windows-build` and `windows-unit-tests`; in the
  full tier `linux-build`, `linux-asan`, `linux-tsan`, `windows-build`,
  `win-asan`, the two arm64 build jobs and the sidecar pair jobs; in the
  nightly tier the two daemon lanes, the two ASan stress rigs,
  `shared-cache-vary`, `hydration-browser`, `nginx-protocol-matrix`,
  `envoy-filter` and the two IIS lanes. Jobs whose targets do not embed the
  console (the lint, corpus and fuzz jobs, `pagespeed-lint`) keep the
  committed copy, and so does the nightly `linux-offline-build` on purpose:
  it builds the tree as a git checkout would.
- **The committed snapshot.** `admin_console.html` and
  `admin_console.html.srchash` on `master` are a snapshot for builds from a
  git checkout. Feature pull requests do not commit them, so two console
  changes never conflict on them. The snapshot is refreshed at each release
  freeze by an ordinary pull request titled `chore(console): refresh bundle
  snapshot`: run `pagespeed/system/console/build.sh` on a clean tree with
  neither `VITE_APP_VERSION` nor `CONSOLE_VERSION_STAMP` set (the default
  stamp is `source`), and commit the two files. There is no bot.
- **The stamp.** A committed snapshot and every CI build carry the fixed
  stamp `source`, which does not change from commit to commit, so the same
  console source gives the same bundle on every branch. The release lane
  rebuilds the console with the release version (`VITE_APP_VERSION`, set
  explicitly in its vendor job); that bundle is what the packages and the
  source tarball ship. `CONSOLE_VERSION_STAMP=describe` gives a developer a
  `git describe` stamp; `check-bundle-stamp.sh` rejects a committed
  `-dirty` one.
- **The drift check.** `pagespeed/system/console/check-no-drift.sh` compares
  the committed srchash with the hash of the console source
  (`console-srchash.sh`). In the `guards` job (pull requests, merge groups
  and pushes to `master`) it is advisory: a snapshot that lags its source
  is a `::warning::`, and so is a pull request that edits the bundle or its
  srchash (`--changed-from`, the pull request's file list). A `-dirty`
  stamp, product facts out of sync with their canonical file and a missing
  srchash still fail. `--require-fresh` is blocking: the snapshot must
  match the source hash and carry the fixed stamp (no release, `git
  describe` or `-dirty` stamp, `check-bundle-stamp.sh --require-fixed`).
  The release lane runs it in its vendor job, right after checking out the
  tag and before it rebuilds the console (a rehearsal, which builds the
  `master` tip, only warns), and the release-readiness audit runs it on the
  freeze commit, so a stale snapshot is refreshed before the tag is cut.
  `check-no-drift.sh --self-test` and `tools/ci/apply-console-bundle.sh
  --self-test` run with the CI tooling self-tests.

## The nightly tier

`nightly.yml` holds the schedule (04:17 UTC, two cron entries: Monday to
Saturday and Sunday) and `workflow_dispatch`, takes the run-wide `nightly`
concurrency group (one nightly at a time, never cancelled) and calls
`pipeline-nightly.yml@master` (job `nightly`) and `pipeline-full.yml@master`
(job `full`, so its checks are named `full / <job name>` as in the push
tier). The full tier runs on every scheduled night, and on a dispatch only
with the boolean input `full_tier` (default `false`) on `master`: that is the
make-up path for a missed or late night, and a dispatch on any other ref
never reaches it. A release-candidate nightly dispatch leaves `full_tier` off,
because the candidate's `CI` dispatch with `full: true` covers the full tier.
The `full` job grants `actions: read` and `contents: read`, what the full
tier's `changes` job requests. The other inputs reach the jobs as strings and
every one is validated before use: `fuzz_seconds` and
`duration` (1 to 1800 seconds), `concurrency`, `protocols`, `arms` and
`severity`.

Nothing in the nightly tier writes to GitHub and nothing reads a secret. Both
the caller and the called workflow hold `contents: read` only (the full tier's
call adds `actions: read`). The one writer in `nightly.yml` is the hosted
`nightly-red` job after the full tier (see "The nightly-red issue" under
"Report jobs"); the nightly tier itself has no report jobs: a lane that
finds something goes red, writes the job summary and uploads its evidence
(kept three days, seven for the IIS matrix). Opening a tracking issue for a finding, or proposing the refreshed
vulnerability snapshot as a pull request, needs a write token and belongs to
a separate hosted bot job with its own token in a protected environment; it
is not part of this tier.

Fuzz crash reproducers and corpora are uploaded as workflow artifacts of a public repository, so treat them as public evidence for three days: anyone who can view the run can download them. A crash that is also a security problem should be reported privately and its evidence not left to the schedule; delete the artifact from the run if needed.

| Job | Class | What it does |
|---|---|---|
| `console-bundle` | hosted | builds the admin console bundle from source as the `nightly-console-bundle` artifact for the jobs that embed it (see "Admin console bundle") |
| `nightly-vendor` | fleet-heavy | vendors the dependencies once (`tools/vendor-deps.sh`) and hands the tree to every other job through a vendor tarball or `actions/cache`, as described under "Artifacts" |
| `linux-offline-build` | fleet-heavy, fleet only | stages the vendored tree in a fresh directory and rebuilds both server modules in the dev image with `--network none`, using the release lane's build flags (`-c opt --config=hardening --config=hardening-cet`): `--repository_disable_download` serves repository-cache hits and refuses every download, `--lockfile_mode=error` asserts the committed lock, and the pinned Bazel is fetched online beforehand into a `BAZELISK_HOME` the offline container mounts. A dependency that stops being vendored fails here and not on a release day, and a failure lists the repositories and URLs the build tried to reach. The build shares no state with the other lanes (fresh directory, own output base, remote cache off) and is always cold, 60-90 minutes on a heavy runner, so like `envoy-filter` it runs nightly only and not on every merge |
| `apache-asan-stress` | fleet-heavy-fast, fleet only | ASan module under graceful reload and restart load in the Apache rig; the sweep step is the gate |
| `apache-daemon-lane` | fleet-heavy | the Apache system tests with the daemon lane required (the module embeds this run's `nightly-console-bundle`), then the admin console's live Playwright project (one worker) against the test server left running, and its optimizer cache spec again with the cache volume taken away, put back, and after a graceful reload; the report is kept on failure |
| `nginx-daemon-lane` | fleet-heavy | the nginx system tests with the daemon lane required, including the HTML cache conformance table in one unsharded run: a row that skips for a reason the lane does not allow, or fewer rows than the nginx lane keeps, fails the job (`test/system/conftest.py`); the logs are kept on failure |
| `shared-cache-vary` | fleet-heavy, fleet only | the Apache and nginx modules built from the tree, in the packaged install of the pinned optimizer pair, behind nginx `proxy_cache` and Varnish (stock and device-class keyed): fails when a cache hands one client another's image variant (`test/system/shared_cache/run.sh`). By default the packaged install comes from the public package repository, with the fresh library swapped in; the `shared_cache_packages=local` dispatch input installs the module packages built from the tree and the pinned optimizer release (verified against the pin) instead, so the check can run before the pair is published; such a dispatch is titled `Nightly (local packages)` and its job summary names the mode. It does not show repository contents, signatures or the `install.sh` path. Then the nginx system tests that the nginx lanes always skip, in a container with the distribution's nginx and its Brotli module: a start as root, a Brotli copy, stored gzip copies, client addresses behind a proxy (`test/system/nginx/run_packaged_nginx_tests.sh`; a skipped case fails it) |
| `hydration-browser` | fleet-heavy, fleet only | the Apache and nginx modules built from the tree, in the packaged install of the pinned optimizer pair, serving pinned React, Next, Vue, Nuxt and Svelte fixtures to real Chromium with detection on and off (`test/browser/hydration/run_module_check.sh`); in the same images, pages that name their own files with an `integrity` hash in Chromium, Firefox and WebKit, without and with the optimizer and after a restart (`test/browser/integrity/run_module_check.sh`), and files that two origins of one site share, over HTTPS (`test/browser/same_origin/run_module_check.sh`) |
| `nginx-asan-stress` | fleet-heavy-fast, fleet only | the same for the nginx module |
| `nginx-protocol-matrix` | fleet-heavy, fleet only | the proxy-cache race smoke over HTTP/1.1 and HTTP/2 (`protocols` input to change the list), and the nginx smokes for failed reloads, the native fetcher (IPv6, remote configuration, TLS verification), Web Bot Auth, license enforcement and a stalled zero-copy stream |
| `full-tree-lint` | fleet-heavy, three shards | clang-tidy over the whole tree, split into three matrix shards by a hash of the file path, the backstop for what the pull request lint's include graph cannot see |
| `fuzz-css`, `fuzz-html`, `fuzz-packs`, `fuzz-url`, `fuzz-js` | fleet-heavy | an ASan replay floor plus a bounded libFuzzer campaign per surface; corpora persist across nights in `actions/cache`; the JS lane classifies its artifacts and fails only on needs-triage ones; the URL lane runs GoogleUrl on the ada parser in its invariant mode, then in its differential mode against googleurl, which fails on a difference outside the known classes (`tools/ci/url-fuzz-lane.sh`). A failing fuzz input is a reproducer, so libFuzzer's output goes to a log (`tools/ci/fuzz-evidence.sh quiet`) and the job log and summary carry exit codes, status lines and counts only; units and logs are uploaded only encrypted with age to `tools/ci/fuzz-evidence-recipient.txt` (nothing is uploaded when encryption fails); a corpus is cached only after `tools/ci/scrub-fuzz-corpus.sh` has moved every input that fails on the current commit out of it |
| `fuzz-url-arm64` | hosted arm64 (`ubuntu-24.04-arm`) | the URL lane on arm64: vendors and builds as the full tier's hosted arm64 jobs do, then runs `tools/ci/url-fuzz-lane.sh` with the same evidence rules |
| `iis-asan-systest` | fleet-iis | ASan build of the IIS module under recycle-under-load stress |
| `iis-appverif-matrix` | fleet-iis | the zero-copy merge gate, then the Application Verifier provider matrix (`arms` input) |
| `envoy-filter` | fleet-heavy, fleet only | builds the Envoy filter against Envoy 1.40 and runs its four unit tests (`tools/ci/envoy-filter-build.sh`), every night. The filter is an experimental port that no package ships and its build is long, so this is its only CI job (not in the PR or full tier). No hosted twin; it fetches into a per-runner repository cache, pruned at job start. A cold run is about an hour on 8 cores |
| `nvd-scan` | hosted | rebuilds the vendored-dependency CVE snapshot from the live feed and uploads it with the report; no API key, so a rate-limited run skips instead of failing |
| `dep-scan-nightly` | hosted | the live-database scan of the npm lockfiles, and the pin staleness check |
| `selinux-policy` | hosted | the PR tier's SELinux policy check (`tools/ci/check_selinux_policy_loads.sh`), every night: the policy module the generic rpm ships, built in the dev image (built cold) with the package build's recipe, must load into an `almalinux:9` targeted policy store and give the daemon's files their labels, and the same on EL8 and EL10; catches drift in the images. Runs with `--require-recipe`, so a missing build recipe fails it |
| `upgrade-rehearsal-1-13` | hosted | the PR tier's three upgrade legs from the archived 1.13.35.2 release, every night; here a failed download of the archived files is a red job |
| `url-corpus-check` | hosted | regenerates the shared URL corpus and its googleurl reference file from fresh, SHA-256-verified downloads of the pinned sources (`tools/url-corpus/generate.py --check`) and fails unless every byte matches the committed files |
| `msi-build-ps51` | hosted (`windows-2022`) | builds the IIS installer with `install/iis/build-msi.ps1` under Windows PowerShell 5.1 (`shell: powershell`, as the release lane does) against a stub module DLL, plus the older installer variant the upgrade gate uses; fails if the script breaks under 5.1. No signing, no secrets |

**Where the pin staleness check lives.** The blocking dependency gate of the
pull request tier scans against the pinned grype database in
`tools/sbom/grype-db-pin.json`. `dep-scan-nightly` runs
`tools/sbom/provision-grype-db.sh --enforce-age`, which fails the job once the
pin is older than its `max_age_days`. It is deliberately a scheduled check: a
forgotten pin reddens the nightly and never someone's pull request. Bumping
the pin is a reviewed change to the pin file.

**No images in the nightly scan.** `dep-scan-nightly` scans the npm lockfiles.
The C and C++ libraries linked into the module are the subject of `nvd-scan`.
The package-test images exist only on a machine that built them, so no
scheduled job scans them; `tools/sbom/dep-scan.sh --images` does it by hand
and fails when it finds no image to scan.

**A scan that did not run.** `dep-scan-nightly` fails when it scanned nothing:
no tools after the retries, or no vulnerability database. When only the live
database is missing it uses the pinned one and prints its date. The pull request
tier's `dep-scan` gives a warning instead, because a pull request cannot
repair a download host. The release's scan fails without its tool or database.

The Linux jobs run in the dev image as the host user. Each starts one named
container (`nightly-<job>-<run id>-<attempt>`), runs its steps in it with
`docker exec` so a test rig's processes survive from step to step, and
removes it by that name in its last step. The container never mounts the
container socket and is never privileged.

## Report jobs

A job that files or closes an issue never runs on the build runners. The
build job uploads a small artifact (the findings text, plus a `lane-ran`
marker file that says the lane reached a verdict) and a hosted `report` job
with `issues: write` downloads it and posts the result. Without the marker,
or without the artifact, the report job leaves the issue alone, so a failure
before the lane ran cannot close a live issue. Only a run on the default
branch changes the issue; a branch dispatch is a dry run. The gate enforces
the split (rule f): every reusable workflow declares a top-level
`permissions:` block with no write access, and a write permission (quoted or
not) is allowed only on a job with a hosted `runs-on`. Report jobs check out
`master` for the tools they run, because they hold a write token.

### The schedule guard

GitHub's cron is best effort, so an external scheduler also dispatches
`nightly.yml` every night (with `full_tier` set, which reproduces what a
scheduled night runs). The hosted `guard` job makes a first-attempt scheduled
run skip all its work when a real night started in the previous 20 hours.
The skipped run ends green and its job summary names the run it deferred to;
it does not cancel itself. A real night is a run on the default branch that is not
cancelled and is either a scheduled run or a full-tier dispatch; the run
title (`run-name`) marks the latter `Nightly (full)`. Other dispatches,
cancelled runs and scheduled runs that deferred (every job but the guard
skipped) never count, so they cannot suppress a night. To judge a night, look
at the run that did the work, not at the deferring scheduled run. A
dispatch and a re-run never skip. The guard runs inside the `nightly`
concurrency group, so a late cron run that waited for a running dispatch sees
it and skips. A queued dispatch can be replaced by a newer queued run of the
group; it then reads `cancelled`, is not counted, and the cron run proceeds.
If the guard cannot read the run list it lets the run proceed, and if the
guard job itself fails the jobs still run. A skipped run has no `full` job,
so `nightly-red` stays silent for it and still reports a real red.
One edge remains: a queued full-tier dispatch that the guard counted and a non-full hand dispatch then replaces in the group is a lost night, so avoid hand dispatches during the nightly window.

### System tests that no lane runs

A system test may skip in a lane that lacks what it needs, but must run in
another one. The hosted job `never-run` in `nightly.yml` (`System tests no
lane runs`; `actions: read`, `contents: read`, no secret) reads the logs of
the night's system-test jobs after both tiers and fails when a test skipped in
all of them, or when none of them collected it (`tools/ci/never_run_tests.py`;
its `LANES` name the jobs). It also fails, without a verdict on the tests,
when what it read from a log differs from pytest's own totals. Known cases are
in `test/system/never_run.txt` with their reason; an entry that runs again
fails too. A test that needs something only some runners have gets a reason
that starts with `some runners:`; it may pass or skip, and fails for any other
outcome or when no lane collects it.

When one of those jobs was skipped (no runner was available, for example) or
failed, the night is not judged: the job stays green, with a
warning and a line in its summary, and its step `The night was judged` is
skipped.

A release needs a judged night, no older than the last change to a test or a
lane: `never_run_tests.py --release <commit>` finds it, or says that there is
none and fails. For a change that cannot wait there are two ways:

- Dispatch `nightly.yml` on `master` with `full_tier` set, with the release
  commit at its tip. It counts like a scheduled night, once every lane in it
  succeeded.
- `never_run_tests.py --release <commit> --exception "<reason>"` passes
  without one. The reason is printed as a warning and goes into the job
  summary; without a reason the check still fails. The reason is public: do
  not name an unpublished fix in it.

### The nightly-red issue

`nightly.yml` has the hosted job `nightly-red` (`Nightly full-tier
report`): `needs: [full]`, runs whenever `full` was not skipped,
`actions: read`, `contents: read` and `issues: write`, no secret. It runs
`tools/ci/nightly_red_report.sh` from `master`. The caller sees one result
for `full`, and a `continue-on-error` job never turns it red, so the script
reads the run's own job list and judges each `full / <job>` itself:

- **skipped** never counts as green, and is never listed as failed either;
  the issue names skipped jobs on a line of their own.
- **green** is `success`, plus a success of every step named for the job in
  `RUNTIME_STEP_CHECKS` (`<job name>=<step name>` lines). This repository
  sets `full / Windows ASan=Run the unit tests under ASan`, so a Windows ASan
  job that did not run its tests is red.
- **failed** is everything else (failure, cancelled, timed out, a green job
  whose checked step did not succeed).

When a job failed, the script opens one issue titled `Nightly full tier red`
with the label `nightly-red` (created on first use), or comments on the open
one and replaces its body. Per failed job the body lists the job, the SHA,
the failing targets from its log (`tools/ci/failing_targets.sh`; `none
extracted` when the log names none, `timeout-only` when every one timed
out, `from the whole job log` when the failed-steps log was not available
and the whole job log was read instead, so a line from a retried step can
appear), the last completed run in which that job was green and the commit
count since, and a marker line `<!-- nightly-red-job: <job name> -->`. A
`Skipped` line lists the skipped jobs, or `none`. The last green is searched
in the completed runs on `master` of `nightly.yml`, of `ci.yml`'s
`workflow_dispatch` and of `ci.yml`'s push, created before this run (the
run's own creation time, which a re-run keeps), newest first, whatever their
event (a scheduled night, a `full_tier` or `full: true` dispatch, a push), so
a missed night does not hide it. `REPORT_MAX_LOOKUPS` (12) counts only runs
that ran a `full / ` job, so a day of push runs without the full tier does
not use it up; `REPORT_MAX_API_CALLS` (40) caps the jobs calls of the search.
When none is found the body says `no green within <N> completed full-tier
runs`, with `(API call ceiling reached)` when the ceiling ended the search.
The body names jobs, SHAs, targets and run links only.

When no job failed, the open issue is closed, with a comment, once every job
named by a marker line is green in this run. **A re-run never closes it:** on
`GITHUB_RUN_ATTEMPT` 2 or later the script only comments, because a re-run
that goes green is a flake signal and not evidence of a fix. Every read is
retried on a transient failure (HTTP 5xx, a timeout, a dropped connection),
up to 5 tries with a doubling delay from `REPORT_RETRY_BASE_SECONDS` (10 s);
writes are sent once. An API failure that outlasts the retries, or one that
is not transient, fails the job, so a reporter that could not report is
visible. A run on any
ref other than `master` is a dry run that prints what it would write.
`tools/ci/test_nightly_red_report.sh` and `tools/ci/test_failing_targets.sh`
(in `CI tooling self-tests`) pin this behaviour.

## The full tier

`pipeline-full.yml` is self-contained: it vendors and builds for itself
instead of waiting for the PR tier, so the two run side by side. Its
artifacts carry the `full-` prefix. The IIS system tests (the PR tier's IIS
legs) are not part of it.

**When it runs.** Two callers name it `full`:

- `ci.yml`: a `workflow_dispatch` with `full: true` (every release
  candidate), a pull request labelled `ci:full`, and a push to `master`.
- `nightly.yml`: every scheduled nightly, and a nightly `workflow_dispatch`
  with `full_tier: true` on `master` (see "The nightly tier").

The repository variable `FULL_TIER_TRIGGER` decides the push: unset, or any
value other than `nightly`, runs the full tier on every push to `master`.
With `nightly`, a push runs it only when the pushed range changes the full
tier's own definition: `.github/workflows/pipeline-full.yml`, `nightly.yml`,
`pipeline-nightly.yml`, `ci.yml` (it holds this trigger, so a change to it
proves itself at once), anything under `.github/actions/`, every
`tools/ci/` file `pipeline-full.yml` names (as `tools/ci/<file>` or
`tools\ci\<file>`), and the `tools/ci/` files those files name in turn
(one level). The hosted `Full tier scope` job (`full-scope` in `ci.yml`)
decides it with `tools/ci/full_tier_scope.sh`, read from `master`, never
from the tree under test, and publishes `full_tier_change`. The range is
not the last commit: it starts at the head of the last push run of `CI` on
`master` in which `Full tier scope` succeeded (`tools/ci/push_range_base.sh
--require-job`), because GitHub replaces pending push runs in a merge burst
and a full-tier change in a replaced run must still be seen. The full tier
is skipped on a push only when `full-scope` succeeded and printed `false`;
a failed or undecided scope job, no usable base or an API failure runs it.
`CI gate` accepts `full-scope` and `full` as skipped.

| Job | Class | Guard | Notes |
|---|---|---|---|
| `changes` | hosted | none | the `sidecar_pair` path filter (see "The sidecar native pair"); `true` on every `workflow_dispatch` and scheduled nightly |
| `console-bundle` | hosted | none | builds the admin console bundle from source as the `full-console-bundle` artifact for the jobs that embed it (see "Admin console bundle") |
| `vendor` | `fleet-heavy` | general | vendors the dependency tree; publishes it through the hub when the runner environment provides one, else `actions/cache` |
| `linux-build` | `fleet-heavy` | general | builds both server modules and the test targets, runs the module symbol checks, uploads the module bundle |
| `linux-asan` | `fleet-heavy-fast` | general | ASan, UBSan and LeakSan over the unit tests, with redis, memcached and a six-node Redis cluster (`tools/ci/start-redis-cluster.sh`) on a per-run network. The test container shares the cluster's network namespace, because the cluster tests connect to `localhost` |
| `linux-tsan` | `fleet-heavy-fast` | general | TSan over the same tests (`seccomp=unconfined` for TSan's address-space layout, all capabilities dropped) |
| `apache-sys-tests` | `fleet-light-native` | general | runs the built module in the dev image with only the low-port capability, in parts that run side by side (see "System tests in parts"); failure diagnostics are uploaded |
| `nginx-sys-tests` | `fleet-light` | general | the same for the nginx module |
| `windows-build` | `fleet-windows` | general | release build of the IIS module; its bundle feeds `win-appverif` |
| `win-asan` | `fleet-windows` | general | Windows ASan build and unit tests; fails when LLVM 19 with its sanitizer runtime is not found (a hosted runner installs it) |
| `win-appverif` | `fleet-iis` | only | Application Verifier, full page heap and concurrency fuzzing on the IIS worker process. Needs the IIS role, administrator rights and the Windows SDK debugging tools, so it has no hosted side and a fork or Dependabot pull request skips it |
| `linux-arm64-build`, `linux-arm64-unit-tests`, `linux-arm64-apache-sys-tests`, `linux-arm64-nginx-sys-tests` | hosted (`ubuntu-24.04-arm`) | none | the arm64 build vendors for itself into `actions/cache` and uploads its module bundle; the unit tests start beside the build (they use none of its outputs), restore the same vendored tree (and vendor again on a miss), and the system tests use the bundle and run in parts too. The build and unit tests share one Bazel disk cache entry per ISO week (`mod-pagespeed-bazel-disk-arm64-<YYYY-Www>`, restored by prefix, capped at 3G before the save), so the hosted jobs add at most one multi-GB entry a week to the repository's 10 GB `actions/cache` quota instead of one per run |
| `sidecar-pair` | `fleet-heavy` | switch, `sidecar_pair` filter | builds the sidecar's native pair for x64, gates it and runs the sidecar tests with the live nginx tests against it (see "The sidecar native pair") |
| `sidecar-pair-arm64` | hosted (`ubuntu-24.04-arm`) | `sidecar_pair` filter | the same for arm64 |

Notes on the full tier:

- The Bazel flags of `linux-build`, `linux-asan` and `linux-tsan` live in
  `.bazelrc` as `--config=ci-build`, `--config=ci-asan` and `--config=ci-tsan`
  (compiler, `--keep_going`, the sanitizer configs and their
  `ASAN_OPTIONS`/`LSAN_OPTIONS`/`UBSAN_OPTIONS`/`TSAN_OPTIONS`). They are the
  one definition CI and the bisect script share. The command line keeps only
  the remote-cache and jobs choice, `--nocache_test_results`, the targets and
  the redis/memcached `--test_env` values; container flags stay in the
  workflow. Change a job's flags in `.bazelrc`, not in the YAML.
- Sanitizer jobs wait for `linux-build` (not only for `vendor`), so they never
  compete with the build for a heavy slot.
- Running the same builds locally, in the dev container: see the compiler and
  linker settings in [DEVELOPER.md](../../DEVELOPER.md).
- Containers run as the host user. The job supplies a passwd file that names
  that user `dev`, the name the dev image's sudo rules know. No job mounts the
  container socket or runs a privileged container.
- With none of the runner-environment variables set (a fork or Dependabot pull
  request, or a runner without a cache), every general-guard job runs on a
  hosted runner without the remote cache and without host paths.
- The hosted arm64 jobs are in this tier and not in the PR tier because a cold
  hosted arm64 build has no warm cache. Promote them after a timing run.
- A failed system-test run uploads one diagnostics tarball as an artifact;
  that collection and upload are best effort and cannot change the job result.
- Stale Windows runner state matters to `win-appverif`: Application Verifier
  and page heap settings for the worker process are machine-global, so the job
  clears them before arming and again at the end, even on failure.

### Bisecting a red full-tier job

`tools/ci/bisect-job.sh` bisects a red `linux-asan`, `linux-tsan` (test
bisect) or `linux-build` (build bisect) on one Linux build host. Other
full-tier jobs are out of its scope. Per-repository values (job names,
container flags and environment, services, the vendor command) are in
`tools/ci/bisect-job-table.sh`; `tools/ci/test_bisect_job.sh` checks them
against `pipeline-full.yml`, so a workflow change that is not mirrored there
fails CI.

```bash
export BISECT_ROOT=/absolute/path/for/bisect/runs   # required, never defaulted
tools/ci/bisect-job.sh start --job linux-asan --bad <sha> --good <sha> \
  --run <run-id> --repo <clone url or path>         # prints <id>, returns at once
tools/ci/bisect-job.sh status <id>                  # state, last log lines, exit
tools/ci/bisect-job.sh resume <id>                  # continue an interrupted run
```

Host prerequisites: `docker`, `git`, `gh` (authenticated), `flock` and
`setsid` (util-linux), `nice` (and `ionice` where present), and `bazel`
(bazelisk) for vendoring; MOD vendoring (`tools/vendor-deps.sh`) also needs `python3`.

`--targets-file <file>` (one label per line) replaces `--run`. `--cpus`,
`--memory-gb`, `--runs-per-test` and `--remote-cache-url` (read-only use)
are optional. The run writes `BISECT_ROOT/<id>/{state,log,result.json,exit}`.
`result.json` has `status` (`culprit`, `inconclusive`, `env-dependent`,
`external-drift-or-stale-good`, `no-targets`, `too-many-targets`),
`first_bad`, `skips`, `targets`, `timeout_only`, `rebuilt_images`, `steps`,
`bad`, `good` and `job`. `start` and `resume` exit 0 when launched, 2 when
refused, 3 when another bisect holds the lock.

How it decides:

- The targets come from the failed job's log (`gh run view --job <id>
  --log-failed`, or when that gives nothing the job logs API with `gh api
  --allow-escape-sequences`) through `tools/ci/failing_targets.sh`. No target,
  or more than 10 (`BISECT_MAX_TARGETS`), means no bisect.
- The bad endpoint must fail and the good one pass first (otherwise
  `env-dependent` or `external-drift-or-stale-good`). Then `git bisect start
  --first-parent` and `git bisect run`.
- A step is bad when a recorded target fails the same way (a compile failure
  of a recorded target counts in a test bisect too), good when all recorded
  targets pass or build, and skipped for anything else: a commit whose
  `.bazelrc` predates the job's `ci-*` config, a vendoring or image failure, a
  build error in another target.
- Each step uses the commit's own `.bazelrc` config, vendored tree (kept per
  vendor key under `BISECT_ROOT/vendor/`) and content-hashed dev image (built
  only when the host lacks it; a rebuild is listed in `rebuilt_images`), with
  `--nocache_test_results` and a private `--disk_cache`. MOD's redis and
  memcached run on the run's own network under their short names as network
  aliases.
- Disk: each step copies the vendored tree into the work tree, and the
  script never prunes `BISECT_ROOT`; operators prune it.

Host safety contract:

- Every container and network name starts with the run id
  (`bisect-<repo>-<job>-<utc>-<pid>`) and is recorded before it is created.
  Cleanup removes only those names. Nothing else is stopped, removed or
  pruned, no image is retagged or removed, and no process is signalled.
- `BISECT_ROOT` must be absolute and outside any `actions-runner*/_work`
  tree (checked on the resolved path before anything is created). One bisect runs per host (`flock` on `BISECT_ROOT/.lock`).
- A step container runs with `--cpu-shares 128` and `--cpus`/`--memory` caps
  (defaults: a quarter of the host's CPUs, at most 16; 2 GiB per CPU, at
  least 16 GiB), and Bazel `--jobs` equals the CPU cap. Service containers
  get a small fixed cap. Host-side work (the docker client, vendoring, image
  builds) runs under `nice` (and `ionice` where present); that does not carry
  into a container, so the share inside comes from the caps alone.
- Host Bazel (vendoring) runs with `HOME` and `--output_user_root` (the
  install base) under `BISECT_ROOT/<id>`. A `PATH` shim keeps the vendor
  script's own `--output_base`, records it and shuts that server down when
  each call returns; the exit trap shuts down any recorded one that is left
  and removes only the trees under `BISECT_ROOT/<id>`.
- `resume` first removes the containers the earlier worker recorded.

## The release ref guard

Release pipelines start with the `ref-guard` action
(`.github/actions/ref-guard`, logic in `tools/ci/ref_guard.sh`). It refuses
any ref but `master` and release tags whose commit is on `master`, and any
event outside the allowed list; a manually dispatched release may only name a
tag that already exists and is reachable from `master`. The allowed tag glob
is a parameter (`module-v*` for the module lane). The action runs after a
checkout of `master` with full history and tags, so the guard code is never the
tree being released.
`tools/ci/test_ref_guard.sh` is its self-test.

Candidate mode (`candidate: true`, with the dispatch's `sha` and `dry_run`)
lets a manual dispatch on `master` name a release tag that does not exist yet,
so the module lane can build and check it without a pre-release tag. The guard
then requires the event `workflow_dispatch`, the ref `refs/heads/master`,
`dry_run` true, a tag absent from the remote that is `X.Y.Z` or `X.Y.Z-rc.N`,
and a 40-hex `sha` equal to the commit the run is at; the ref it outputs is
that commit. The run never enters the `release` environment, and ends with a
seal of its artifacts (docs/ci/release.md, "A candidate run").
`tools/ci/check-workflow-shape.sh` requires every `environment: release` job
of the module lane to refuse a dry run, a candidate and a rehearsal in its
`if:`. The nginx.org lane (`nginx-org-rebuild.yml`) is dispatched on master
for the module release in its `module_tag` input; the same rule (release-env)
requires its `release` jobs to refuse a dry run, its event guard to admit
exactly `refs/heads/master` (the `eg_refs_for` entry), a person and a
`module-vX.Y.Z` tag, and every checkout to be the run's own commit
(docs/ci/release.md, "The nginx.org rebuild lane").

A real run of a tag whose message names a candidate run (the
`Release-Candidate-*` trailers) adopts that run's artifacts instead of
rebuilding them (docs/ci/release.md, "Adopting a candidate run"). The shape
gate keeps that safe: the module lane's jobs whose `if:` has
`needs.adopt.outputs.adopted != 'true'` must be exactly the adoptable jobs of
`tools/ci/release_adopt.py schema --print`, a job without that condition may
download only artifacts that the adopting run holds, and the `adopt` job
uploads the schema's re-uploaded set and `adopt-binding` (rule adopt-shape,
fixtures `good-adopt` and `bad-adopt-*`). `tools/ci/release_job_graph.py
compare` renders the lane's conditions for a plain dry run and a tag push
without trailers, where the adoption terms fold away.

Rehearsal mode (`rehearsal: true`) is the weekly lane rehearsal
(docs/ci/release.md, "The weekly rehearsal"). The guard then requires the
event `schedule` or `workflow_dispatch`, the ref `refs/heads/master`, an empty
tag, `dry_run` true and no candidate; the ref it outputs is the commit the run
is at. A `schedule` event is refused unless it is a rehearsal. The event
guards of the module lane and of the two gates it calls allow `schedule` for
that reason. The weekly caller is `release-rehearsal.yml`; a red run is
reported by the nightly's red reporter under the label `lane-rehearsal-red`
(`REPORT_LABEL`, `REPORT_TITLE`, `REPORT_JOB_PREFIX` and `REPORT_HISTORY` of
`tools/ci/nightly_red_report.sh`; the defaults are the nightly's).

## The queued-run sweep

A job whose runner label nothing serves (a retired label, or a runner class
that is not registered while `FLEET_ENABLED` is on) queues for days instead
of failing. With `FLEET_ENABLED` off the guard skips the job, so nothing
queues. `sweep-queued.yml` runs hourly on a hosted runner and calls
`pipeline-sweep.yml`, which runs `tools/ci/sweep-queued-runs.sh`: it lists
runs in `queued` or `waiting` status whose latest attempt started more than
30 minutes ago (`run_started_at`, so a re-run of an old run is not stale; the
script falls back to `created_at` only when that field is empty), keeps any
run with a job that has a runner and any run of a workflow on the skip list
(`Release` by default, because a run that waits for a manual approval looks
the same), and cancels the rest with one log line each. `--dry-run` only logs.

The threshold is a repository variable: set `SWEEP_MAX_AGE_MINUTES` (a whole
number of minutes) to override the 30 minute default. The logic is tested
against a fake `gh` by `tools/ci/test_sweep_queued_runs.sh`, which the sweep
job runs first.

## IIS infrastructure failures

The IIS system tests run on a real IIS, and a host can fail them on its own:
the test site cannot bind its ports (`appcmd start site` keeps failing with
hresult 0x80070020), or HTTP.sys cannot bind its IPv6 transport until the
host reboots. In the measurement of 2026-10-30 to 2026-11-06 all 9 merge-queue
failures of `IIS System Tests` were of this kind, on one runner. Each one
ejected a pull request from the queue and rebuilt the entries behind it.

- **Classify.** When the setup script (`test/system/setup_iis_full.ps1`)
  gives up on starting the site it writes `infra-class.txt` (a reason token:
  `iis-site-start` or `httpsys-ipv6-wedge`) into the evidence directory.
  After a failed test step, `tools/ci/iis_failure_class.py` reads it:
  `infra <reason>` for a known token, `test` for anything else (no marker,
  an unknown or malformed one).
- **Retry once, elsewhere.** A `test` failure fails `iis-sys-tests` as
  before. An `infra` failure ends it green, with a warning that names the
  runner and the reason and the outputs `failure_class=infra`,
  `failure_reason` and `runner`. Then `iis-sys-tests-retry` queues two legs
  on `fleet-iis`. The leg that lands on the runner that just failed holds it
  without testing until the other leg has a runner (it reads the run's job
  list, hence `actions: read`), then ends green; with no other runner in 40
  minutes it fails. Every leg that lands elsewhere runs all the tests, and
  any failure there fails the job, an infrastructure failure included. A
  marker can therefore cost one retry, but it cannot turn a failing test
  green. The steps are shared with `iis-sys-tests` through a YAML anchor.
  Before the tests start, the job deletes any marker left in the evidence
  directory, so only this run's setup can write one.
- **Application Verifier: once, on the same runner.** `win-appverif` uses
  the same marker and classifier, but its verifier settings are machine-global,
  so it retries an `iis-site-start` failure once on the same runner, after 60
  seconds for the binding to drain. A test failure and a
  `httpsys-ipv6-wedge` (which needs a reboot) are not retried.
- **Required, not by convention.** `fleet-only-skip-check` (and so the `CI
  gate`) fails when the first attempt ended with `failure_class=infra` and
  `iis-sys-tests-retry` did not conclude `success`, whatever skipped it. The
  release lane's gate reads the first attempt's step `Classify the failure`:
  when it concluded `success` (the host failed and the job ended green), at
  least one `IIS System Tests (retry N)` leg must be `success` and every leg
  listed must be `success`.
- **Re-running.** Re-run all jobs of the workflow. "Re-run failed jobs" after
  a failed retry leg re-runs that leg alone, in a new run attempt that does
  not hold its sibling: when it lands on a runner other than the one the
  first attempt failed on, it tests as usual; when it lands on that runner,
  it fails at once with an error that says to re-run all jobs (it could
  never be placed elsewhere). The first attempt is not re-run, so its
  outputs, the failed runner's name included, carry over.
- **Drain signal.** `pipeline-pr.yml` runs on merge groups and holds no
  write token (rule queue-route), so the hourly `runner-health` job of
  `pipeline-sweep.yml` reads the `ci.yml` runs of the last 6 hours instead
  (`tools/ci/runner_health.sh`): a green first try in a run attempt that
  has retry legs, and a retry leg whose error says the host failed again,
  are one record each against the runner they ran on. One open issue per
  runner, labelled `runner-health` and titled `Runner health: <runner> (IIS
  System Tests)`, holds the records (one marker line per job, so overlapping
  sweeps count a job once). The second record while the issue is open
  prefixes the title with `[drain]` and asks for the runner to be taken out
  of the pool (docs/ci/runner-environment.md, "Draining a runner"). The
  script changes no runner, label or registration. Closing the issue after
  the repair starts the count again. It is tested against a fake `gh` by
  `tools/ci/test_runner_health.sh`, which the job runs first.

The release lane's gate (`tools/ci/ci_release_gate.sh`) keeps requiring
`pr / IIS System Tests`; the retry legs are not in its list of required jobs:
skipped is fine after a green first attempt, a failed leg refuses like any
other failed job, and after a host failure the rule above applies.

## Infrastructure failure classification

A build runner can drop out in the middle of a job: the job fails with no
failed step and a failure annotation from the runner service saying it lost
communication with the server. The change did not cause that, but `CI gate`
goes red all the same.

`infra-classify.yml` runs on `workflow_run` when a `CI` run completes with
conclusion `failure`. GitHub starts a `workflow_run` workflow from the
default branch only, so a pull request cannot change what runs. It calls
`pipeline-infra-classify.yml@master` (and, in live mode, `pipeline-infra-rerun.yml@master`), which run
`tools/ci/infra_classify.py` on a hosted runner. The script reads the run,
the jobs of the completed attempt and their annotations through the API; it
never checks out or runs the pull request's code.

- **Signature `runner-lost`.** Conclusion `failure`, no step with conclusion
  `failure`, a build runner (`fleet-*` label or runner name), and a failure
  annotation that starts with the runner service's lost-communication
  message. Only `Vendor Dependencies`, `Linux Build` and `Windows Build`
  (under `pr /` and `full /`) count: those jobs run no test suite. The same
  loss in any other job is recorded as `runner-lost-in-test-job` and never
  rerun, because a test can take its runner down. Every other failed job is
  `none`.
- **Eligible for one rerun** only when every clause holds: the run is a
  `pull_request` run, attempt 1, not re-run since, from this repository (no
  fork); the failed jobs, minus `CI gate` and the two jobs that only report
  on other jobs (`HTML cache conformance ran where the system tests ran`,
  `IIS system tests ran or were switched off`), are not empty, hold no IIS
  leg, and are all `runner-lost`; exactly one open pull request has the
  run's branch as head, at the run's head SHA, not opened by Dependabot; and
  no other `CI` run of that branch is queued or running. merge_group and push
  runs are recorded, never rerun: a rerun cannot bring a merge-queue entry
  back.
- **Shadow by default.** The `classify` job holds read access only. It
  writes a table to the job summary and one `::notice title=infra-class::`
  annotation per job with a signature (run, attempt, event, job, runner,
  signature, action, reason). The action of an eligible run is
  `would-rerun`.
- **Live mode.** With the repository variable `INFRA_RERUN` set to `on`, an
  eligible run also gets the `rerun` job, the only one that holds `actions:
  write`. It is a separate reusable workflow, `pipeline-infra-rerun.yml`:
  GitHub checks every job of a called workflow against the caller job's
  permissions at startup, so the read-only `classify` call cannot share a
  file with it. It classifies again and, if the run is still eligible, calls
  "re-run failed jobs" once. Then it lists the branch's runs again: a newer
  run that is now cancelled may have been cancelled by the rerun (the PR
  tier's concurrency group cancels in progress), which is recorded as a
  `rerun-cancelled-newer-run` warning. Attempt 2 is never rerun.
- **Tests.** `python3 -I tools/ci/infra_classify.py --self-test` runs every
  fixture of `tools/ci/testdata/infra-classify/` (API answers of real runs,
  trimmed, and variants derived from them) in both modes, and fails if the
  classify path ever asks for a rerun or the rerun path asks in shadow mode.
  It runs in `CI tooling self-tests` and before each classification.
- **Before merge, nothing of this can run.** A `workflow_run` workflow only
  runs from the default branch, and `ci-dev` cannot exercise it either. The
  self-test is the proof before merge; the notices on real failed runs are
  the proof after it.

## Report-only jobs

A job that fails for reasons nobody has fixed yet turns the default branch
and the merge queue red for every change. It may be made report-only (a
job-level `continue-on-error: true`): a failure still shows on the job, but
not on the run or the `CI gate`. That state must end, so every report-only
job has a line in `tools/ci/quarantine.txt`:

    <workflow file>|<job id>|<job name>|<tracking issue>|<expires YYYY-MM-DD>

`tools/ci/check_quarantine.py` runs in `CI tooling self-tests` on every pull
request, merge group and push. It fails when a report-only job has no line,
when a line names a missing job, another name, or a job that is no longer
report-only (remove the line when the job is fixed), when the expiry is more
than 28 days out, and, after the expiry date (UTC), on every run until the
job is fixed or the expiry is moved with the reason written in the issue
first. Three days before the expiry it warns. The release lane's gate does
not read the file: a quarantined job that the release requires must still
pass at the release commit. The nightly-red issue reads the run's job list,
so a report-only job's failure in the nightly is still reported.

As of 2026-11-11: no job is report-only.

## The tidy sweep

`tidy-sweep.yml` (dispatch, master only) runs `pipeline-tidy-sweep.yml` on a
fleet runner. It builds the compilation database in the dev image the way the
PR lint job does, then runs `run-clang-tidy` with `-checks=-*,<check>` and
`-warnings-as-errors=<check>`. Inputs:

- `check`: with `fix: true` exactly one plain check name, for example
  `modernize-use-using`. With `fix: false` a comma-separated list of check
  names or globs, with exclusions (a leading `-`) allowed after the first
  entry, for example
  `bugprone-*,-bugprone-easily-swappable-parameters,performance-*`. Only
  lowercase letters, digits, `.`, `-`, `*` and `,` are accepted. The artifact
  and patch file names are derived from it with every other character replaced
  by `_`.
- `paths`: space-separated path regexes for `run-clang-tidy`; the default is
  `pagespeed/ net/`, and `pagespeed/ net/ test/` when `tests` is set.
- `fix`: `true` applies the fixes and uploads a patch; `false` is a gate that
  fails on any diagnostic.
- `tests`: `true` adds the test packages the PR tier builds (the same list as
  `linux-build` in `pipeline-pr.yml`) to the compilation database, so `test/`
  sources are analysed. The default is `false`.

The tidy sweep passes its own `-header-filter`, a POSIX extended regular
expression that selects the project's own roots (`base/`, `net/`, `pagespeed/`,
`test/`) positively, with an optional execroot or `./` prefix, because
clang-tidy compiles the pattern with LLVM's regex engine, which has no
lookahead: a negated filter such as `^(?!...)` is invalid there and silently
matches no header. The gate itself has one source: `.clang-tidy`. The PR and
nightly lint jobs and `tools/tidyup.sh` pass no `-header-filter` of their own;
`.clang-tidy` holds `HeaderFilterRegex: '^$'`, so no header is enforced today.
It flips to the sweep's positive form, plus an `ExcludeHeaderFilterRegex`,
once the header debt of the enforced checks has been cleared. In the PR lint
job, the scope is chosen by `tools/ci/lint-select-scope.sh` (self-test
`tools/ci/test_lint_select_scope.sh`) from `git diff --no-renames --name-status
<base>...HEAD`, against the pull request base or the merge group's base commit.
clang-tidy lints each changed `.cc` file under `base/`, `pagespeed/` and
`net/` and, for a changed header, the `.cc` files that include it directly
(`tools/ci/lint-scope-expand.sh`; self-test `tools/ci/test_lint_scope_expand.sh`).
The dependants of those includers are not linted: the build and test jobs still
compile and run them, and the nightly whole-tree lint is the backstop. A header
that no `.cc` file includes directly (after the carve-outs) is followed through
the headers that include it until the `.cc` files are found. A header that is
only included by its bare same-directory name, as the `pagespeed/nginx/`
headers are, has no repo-relative includer and lints no dependant; that gap
predates this change. clang-format checks only the changed C/C++
files, selected by `tools/ci/lint-format-select.sh` (self-test
`tools/ci/test_lint_format_select.sh`): an empty changed list checks nothing and
a missing list fails the step. When no C/C++ file changed the job skips the vendor extract, the image,
the Bazel cache and both containers and still reports success. A diff that
touches `.clang-tidy`, `tools/ci/lint-scope-expand.sh`,
`tools/ci/lint-select-scope.sh`, `tools/gen_compilation_database.py`,
`.bazelrc` or `pagespeed.bazelrc` forces the full-tree mode instead of the
pull request scope, as does a `workflow_dispatch`, an unknown event or a diff
that cannot be computed (an empty base commit counts, and an output file that
cannot be written fails the step); a `.clang-format`, `docker/Dockerfile` or
`docker/Dockerfile.lint` change checks the whole tree with clang-format (the
image pins the formatter). The list is `LINT_TRIGGER_PATHS` in the selection script. The
reason is that a change to the lint's own plumbing can move
findings in any translation unit. The dev image recipes
(`docker/Dockerfile`, `docker/Dockerfile.lint`) no longer force the
full-tree mode: a full lint runs for well over an hour on a build runner,
which a hosted dependency-update pull request for the images cannot afford
inside the job's 120 minute timeout, and the nightly full-tree lint is the
backstop for image changes.

A recursive target pattern such as `//pagespeed/...` leaves out targets
tagged `manual`, such as the fuzz harnesses. `tools/gen_compilation_database.py`
therefore lists the `manual` C++ targets under each recursive pattern it is
given and adds them to the build, so every caller's compilation database
includes their sources. The listing uses `bazel query`, which only loads
packages, with the caller's `--deleted_packages` and `--config=vendored`
(a `common:` config, so the listing stays offline). An analysis error in an
unrelated target cannot stop it, and a package in `--deleted_packages`
contributes nothing. A target that is incompatible with the build platform
(a Windows-only test on Linux) is skipped. If the listing fails, the
generator fails. A listed target that fails analysis is only warned about,
like any other target in the `--keep_going` build, and its sources are
missing from the database.

Census use: dispatch with `fix: false`, `tests: true` and a check list. The
job fails when it finds diagnostics (it is a gate), but the job summary lists
the unique diagnostics per directory and per check, and the `hits.txt` and
`tidy-sweep.log` artifacts hold every one of them. A red census job is expected when it finds hits; the summary line
"clang-diagnostic-error lines" and the error text tell a parse failure ("the hit
count cannot be trusted") from a hits failure ("gate mode: N ... remain").
Hits under `pagespeed/envoy`, `pagespeed/windows`, `pagespeed/iis`,
`net/instaweb/rewriter/generated` and the IIS test directories are not counted. Compiler diagnostics
(`clang-diagnostic-*`) are not counted as hits.

## Merge-queue runs

A `merge_group` run is classified, not refused. The `changes` job (hosted)
starts with the step `Classify the merge group`, which runs only on
`merge_group`. The group is every commit between the default branch, fetched
fresh by the step, and the group head. The group's own `base_sha` is not the
range base: in a stacked queue it is the previous entry's queue commit, which
would hide the entries ahead of it. The classifier refuses unless the default
branch is an ancestor of the group head, and a range of more than 30 commits
(a sanity bound well above any queue depth seen) or one with a merge commit. It resolves every pull request in the group, taking
the last `(#N)` of each commit subject plus the number in the group's
`head_ref` (which must match the head commit), and looks each one up with
`gh api` (5 tries, 2, 4, 8 and 16 s apart); each must be open, or merged into
the default branch by its own group commit. The classifier's exit code decides the route:

| Exit code | Meaning | Route |
|---|---|---|
| 0 | every pull request in the group is from this repository and not from Dependabot | `fleet` |
| 3 | the group holds a pull request from a fork, from `dependabot[bot]` or from another repository | `hosted` |
| anything else | the group cannot be classified | the step fails and `CI gate` goes red |

The classifier refuses (exit 1) when a pull request has lost its head
repository or its fork flag cannot be read, when the range is empty, a commit
subject has no `(#N)`, the `head_ref` cannot be parsed, or a lookup still
fails after the last try. It also refuses a group in which a fork pull request
(not a Dependabot one) changes a file under `.github/` or `tools/ci/`.

The step publishes the exit code as `route=fleet` or `route=hosted`. The step
`Decide the runner route` then settles one `route` output of the `changes`
job for every event: a merge group takes the classifier's value (a missing or
invalid one fails the step); a pull request from a fork or from Dependabot is
`hosted`; any other pull request, a push and a dispatch are `fleet`; every
other event fails.

Every build runner job reads `needs.changes.outputs.route` directly and lists
`changes` in its `needs:`. Its `runs-on` adds `|| needs.changes.outputs.route
!= 'fleet'` to the hosted condition, so a missing or empty route means hosted:

```yaml
runs-on: ${{ (vars.FLEET_ENABLED == 'false' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) || needs.changes.outputs.route != 'fleet') && 'ubuntu-latest' || 'fleet-heavy' }}
```

The route is never passed through `vendor` or any other job that runs the
queued tree's code. The IIS system tests have no hosted twin: `iis-sys-tests`
is skipped when the route is not `fleet`, and `fleet-only-skip-check` accepts
that skip with the notice "merge group holds a fork or Dependabot PR".

| Event | `route` | Build runner jobs | `iis-sys-tests` |
|---|---|---|---|
| `merge_group`, classifier exit 0 | `fleet` | fleet | runs (when its other conditions hold) |
| `merge_group`, classifier exit 3 | `hosted` | hosted | skipped, accepted by the skip check |
| `merge_group`, route missing or invalid | step fails | hosted (the run is red anyway) | skipped |
| `pull_request` from a fork or Dependabot | `hosted` | hosted | skipped |
| `pull_request` from this repository | `fleet` | fleet | runs (when its other conditions hold) |
| `push`, `workflow_dispatch` | `fleet` | fleet | runs (when its other conditions hold) |

The post-merge push may skip the fleet jobs only when the merge queue already proved the commit. The scope script (`tools/ci/pr_tier_scope.sh`) therefore looks up the pull request of every commit in the merge group, taken as every commit between the default branch and the group head (the union of the push range and the last 30 first-parent commits; the proof's own queue branch names the previous entry's commit in a stacked group, so no base is taken from it; the window is as large as the most commits the classifier accepts in a group, so the proof covers every entry of the group, not just this push), and allows that skip only when every one is a pull request from this repository that is not from Dependabot; an unusable push range (no previous tip, not an ancestor, a merge commit, more than ten commits), a commit without a number, or any other or unreadable lookup runs the full fleet tier on the push, so a group that ran on hosted runners is never taken as fleet proof.

A hosted merge-group run is much slower than a fleet one (the hosted legs have
no hub or remote cache, and the Windows unit tests dominate), and a group runs fully hosted when any entry is a fork pull request. Fork
pull requests are rare enough for that to be acceptable.

The classifier is `tools/ci/queue_fork_guard.sh`. The step reads it from
`origin/master` and pipes it to `bash`; it never runs the copy in the
queued tree, and a script missing on the default branch fails the step. The
workflow-shape gate (`queue-guard-reads-default-branch`) requires the step in
the `changes` job, restricts its `run:` block to that read, the exit-code case
that publishes the route (plus `set -euo pipefail` and the default-branch
fetch) and rejects any other read of the script in a workflow file; the
`queue-route` check pins the route step, the `route` output and the `needs:` of
every build runner job.
`tools/ci/test_queue_fork_guard.sh` covers the classifier against a fake `gh`.

The PR-number rule depends on the queue's **squash** merge method: one squash
commit per pull request, its subject ending in `(#N)`. A different method
(merge commits or rebase) must change the classifier first; a group without
that shape is refused.

**Event guard.** A queued tree can change the caller `ci.yml` to call any
other allow-listed fleet pipeline, and it can also produce `push` and
`workflow_dispatch` events of its own (the queue pushes a temporary
`gh-readonly-queue/` branch; a queued job with a write token can dispatch a
workflow). Every one of those pipelines therefore opens with a hosted job
`event-guard` that refuses: any event outside the pipeline's allowed list
(`merge_group` is allowed nowhere but `pipeline-pr.yml`); a ref under
`refs/heads/gh-readonly-queue/` or outside the pipeline's allowed refs; a
`workflow_dispatch` made by `github-actions[bot]` (a dispatch with a workflow
token); and a pull request from a fork or from another repository. The allowed
events and refs are `pipeline-full.yml` (events `push`, `workflow_dispatch`, `pull_request`, `schedule`; refs `refs/heads/master`, `refs/heads/ci-dev`, `refs/pull/*/merge`: `ci.yml` runs it for a push to `master`, a dispatch with `full: true` and the `ci:full` label, and `nightly.yml` for the scheduled nightly and a `full_tier` dispatch), `pipeline-nightly.yml` (`schedule`, `workflow_dispatch`; `refs/heads/master`), `pipeline-tidy-sweep.yml` (`workflow_dispatch`; `refs/heads/master`), and `pipeline-release-module.yml` plus the two gate workflows it calls (`push`, `workflow_dispatch`; `refs/tags/*` and `refs/heads/master` for dry runs). Every fleet job reaches `event-guard` through `needs`,
so a refusal skips the whole fleet. The workflow-shape gate (`event-guard`)
pins the job text, the per-pipeline lists and the edges, scans every workflow file that has a fleet `runs-on` (not a fixed list), and rejects a job between the guard and a fleet job that can still run after the guard failed. Job keys (`if`, `needs`, `runs-on`, `continue-on-error`, `uses`) are matched quoted or with whitespace before the colon. Each job's `if:` is normalised first (folded, literal and plain multi-line forms joined, where a plain value continues on every line indented more than its key and a `#`-led line inside a block scalar is content; lowercased, whitespace collapsed, the space between a function name and its `(` removed). Then, for every job on a `needs` path between `event-guard` and a fleet job (and the fleet jobs themselves, unless the routing-guard rule pins their `if:`), an `if:` that contains `always(`, `failure(`, `cancelled(`, `success(` (unless the whole `if:` is a bare `success()`), `||`, `!` (a negation anywhere, so `!=` and `!= true` too) or `== false` must be exactly `needs.event-guard.result == 'success' && (<inner>)`, optionally inside `${{ }}`, where the parentheses around `<inner>` are one balanced group (parentheses inside string literals do not count) and `<inner>` does not mention `event-guard`; the job must also need `event-guard`, and a block scalar holding the condition must strip its final newline (`|-` or `>-`), since a kept newline is text around `${{ }}`. Otherwise the gate rejects the job by name. Because `!` covers `!=`, an `if:` such as `${{ needs.event-guard.result != 'failure' }}` or `${{ vars.FLEET_ENABLED != 'true' }}` on such a job is rejected as well, although it would be safe; write it as `${{ needs.event-guard.result == 'success' && (vars.FLEET_ENABLED != 'true') }}`. Any other `if:` is accepted as today (GitHub adds `success()` implicitly unless the expression names a status function). The gate also refuses, in every workflow's `jobs:` section, a YAML anchor or alias on a job or on a job-level key other than `steps:` and `env:`, and any `<<:` merge key, because it reads the text and cannot resolve them (anchored step lists and env maps stay allowed).

The `changes` job of `pipeline-pr.yml` refuses the same two cases for itself,
because a queued tree's caller can also reach that pipeline with a `push` on the
queue's temporary branch: before the fork guard step, `Refuse pushes that are
not on the default branch` accepts a push only on `refs/heads/<default>` or
`refs/heads/ci-dev`, and `Refuse dispatches made with a workflow token` refuses
a dispatch made by `github-actions[bot]`. The shape gate
(`queue-guard-reads-default-branch`) requires these two steps and the fork guard
step, in this order, as the first steps after the checkout, each in exactly
this text.

What keeps fork code off the build runners is the runner group, which accepts
jobs only from the listed pipeline files on the default branch (and `ci-dev`),
together with the classifier in the default branch's pipeline; no check in the
queued tree is relied on. The guards above bind runs whose caller
workflow is unmodified; maintainers review changes under `.github/` before
queueing a pull request. A merge group's `ci.yml` comes from the queued tree,
but the pipeline it calls at `@master` is the default branch's file, and that
file reads the classifier from the default branch.

Contributors cannot add their own pull requests to the merge queue. A maintainer reads the full diff of a pull request from a fork, including any `.github/` or `tools/ci/` changes, before adding it to the queue; fork pull requests that change those paths are re-landed from a branch instead.

This narrows the merge-queue boundary; it does not close it. The `@ci-dev`
allow-list entries stay. Pushing `ci-dev` from a `master`-based branch gives its
copies of `pipeline-pr.yml` and `pipeline-full.yml` the queue fork guard and
this guard, but that alone does not close the `@ci-dev` path: it stays open
until the default workflow token permission is read-only and the `ci-dev`
branch is restricted so that only administrators can update it (or the
`@ci-dev` allow-list entries are removed), and `ci-dev` has been pushed again
from the default branch. Until then the policy above applies.

## CI_SCOPE: the fleet scope of the PR tier

The `changes` job of `pipeline-pr.yml` decides, in its step `Decide the fleet
scope`, whether the build runner legs of the PR tier run. It publishes two
outputs, `fleet` and `heavy` (equal for now); `vendor` runs only when `fleet`
is `true`, and every other build runner leg needs `vendor`, so `fleet=false`
skips them all. The hosted jobs of the PR tier, the inline jobs of `ci.yml`
and the whole full tier run as before.

- `workflow_dispatch` always runs the whole PR tier. The step decides it
  inline, whatever `CI_SCOPE` says, so the release candidate dispatch
  (`full: true`) never skips a fleet job. A merge group runs the whole PR
  tier too, except a docs-only merge group under an ALLGREEN queue once
  `DOCS_LANE` is `on` (see "DOCS_LANE: the docs-only lane").
- For every other event the step reads `tools/ci/pr_tier_scope.sh` from
  `origin/master` with `git show`, never from the tree under test, and runs
  that copy. A missing script, a failing script or any output other than
  exactly the two lines `fleet=<true|false>` and `heavy=<true|false>` runs the
  whole tier and leaves a warning.
- The repository variable `CI_SCOPE`, lowercased, sets the level. Unset,
  `full` or any value the script does not know runs everything. `push`,
  `pr-build` and `pr` turn on the push rule.
- **The push rule.** A push to `master` skips the build runner legs when the
  merge queue already proved the same commit and the commit does not change
  the PR tier itself. Proof: the commit has a completed, successful GitHub
  Actions check suite on a `gh-readonly-queue/` branch
  (`gh api repos/<repo>/commits/<sha>/check-suites?app_id=15368`, up to 3
  tries, 2 and 4 s apart; an empty or unparseable answer after the last try
  counts as no proof). A change to the PR tier: any path under
  `.github/actions/` or `tools/ci/`, or `.github/workflows/pipeline-pr.yml` or
  `.github/workflows/ci.yml`, or any input of the vendored-tree cache key
  (`MODULE.bazel`, `MODULE.bazel.lock`, `.bazelversion`, `bazel/`,
  `third_party/`, `tools/vendor-deps.sh`), in the pushed commit; a commit
  without a parent counts as one. The key paths are there so that a push which
  changes them always runs `vendor`, which saves the new tree to
  `actions/cache` on the default branch, where the hosted jobs of later pull
  requests can restore it. The callers grant `checks: read` to the `pr` job
  for the lookup.
- **Log lines.** The script writes one line
  `fleet scope: event=<event> scope=<level> fleet=<bool> heavy=<bool> reason=<text>`
  and, on every push whatever the level,
  `shadow: would_skip=<bool> proof=<true|false|error> pipeline_change=<bool>`:
  what the push rule decides for this commit, so the rule can be measured
  with `CI_SCOPE` unset before it acts. When the commit changes the PR tier,
  the proof is not looked up and the line says `proof=false`.
- **Rollback.** Set the variable back:
  `gh variable set CI_SCOPE --body full --repo We-Amp/mod_pagespeed` (or
  delete it). The next run takes it; nothing else changes.
- **Coverage on a skipped push.** The build runner legs ran on the same
  commit in the merge queue, so a skipped push loses no check of the merged
  tree, with one difference: a push used to run `fuzz-smoke` and
  `iis-sys-tests` whatever changed, while the merge queue runs them only when
  their path filter (`fuzz`, `iis`) fires for the merge group. With the push
  rule on, they therefore run once per merge only when their filter fires;
  the nightly tier's fuzz lanes and IIS lanes cover the rest every night.
  `tools/ci/test_pr_tier_scope.sh` covers the script against a fake `gh`, and
  the workflow-shape gate (`fleet-scope`) pins the step.

## DOCS_LANE: the docs-only lane

A pull request or merge group that changes documentation only does not need
the fleet legs: no build, test or fleet job reads those paths. The
`Decide the fleet scope` step hands a pull request and a merge group to
`tools/ci/pr_tier_scope.sh` with `BASE` (the pull request's or merge group's
base commit) and the repository variable `DOCS_LANE`.

- **The classifier.** `tools/ci/docs_only.sh BASE HEAD` prints exactly
  `docs_only=true` or `docs_only=false`. A change is docs-only when every path
  of `git diff --no-renames --name-only BASE...HEAD` matches its allowlist:
  `docs/`, `changelog.d/`, a Markdown file at the top level except `CLAUDE.md` and `AGENTS.md` (the Lint job's doc version-literal check reads those two), a Markdown file directly under `.oss-scanner/`, `.github/ISSUE_TEMPLATE/` and `.github/pull_request_template.md`. Anything else is false: a path off the list (`tools/ci/` and
  every workflow included), a rename out of a code path (renames are not
  detected, so the old path is listed), a missing or unknown base, a failed
  or empty diff. `pr_tier_scope.sh` reads the classifier from
  `origin/master` with `git show`, like itself, so a pull request cannot
  change its own lane; an unreadable classifier or any other output is false.
  No workflow names the classifier (the workflow-shape gate's `docs-lane`
  rule).
- **Merge groups.** A docs-only merge group counts only while the merge queue
  of `master` groups ALLGREEN, read from
  `gh api repos/<repo>/rules/branches/master` (3 tries). Any other grouping,
  no queue rule, more than one, or a failed read is the full tier. Under
  ALLGREEN a code entry queued ahead of a docs entry merges only on its own
  result, and the docs entry's range (`base_sha...head_sha`) is its own change.
- **`DOCS_LANE`.** Unset, or any value other than `on` (lowercased), is shadow
  mode: the decision is logged and the PR tier runs in full. `on` skips the
  fleet legs (`fleet=false heavy=false reason=docs only`). The `ci:pr-full`
  label always runs the full tier; `workflow_dispatch` and `push` never take
  the lane.
- **Log lines.** On every pull request and merge group:
  `docs lane: mode=<on|shadow> would_skip=<bool> docs_only=<bool> queue=<grouping|none|mixed|error|n/a> pr_full=<bool>`,
  the classifier's own `docs lane: docs_only=<bool> (<reason>)` line, and,
  when the lane would skip, one line saying whether it did (`skipping vendor
  and every fleet job that needs it`) or would have (`shadow: would skip
  ...`).
- **Push burst guard.** Once docs entries can pass the queue without the
  fleet, the queue proof of a docs-only commit covers only that commit. With
  `DOCS_LANE` on, a push whose tip commit is docs-only but whose
  `BEFORE_SHA..SHA` range holds code drops the queue proof and runs the fleet
  legs (`docs lane: burst guard: ...`); in shadow mode the line says what it
  would do.
- **Rollout and rollback.** Read the shadow lines on docs and code pull
  requests first, then `gh variable set DOCS_LANE --body on --repo We-Amp/mod_pagespeed`.
  Roll back with `gh variable delete DOCS_LANE --repo We-Amp/mod_pagespeed`; the next run
  takes it.

## Serving-path filter (shadow)

Today the `nginx_sys` and `apache_sys` path filters are positive lists, so a
change to the engine that no listed path names runs no system test. The
fail-closed rule replaces that: `tools/ci/serving_path.sh BASE [HEAD]` treats
every path as serving unless an explicit not-serving allowlist names it
(documentation, unit tests and corpora, packaging, the other port's sources
and tests, and `.github/`). Under the rule a lane is needed when today's list
matches or not every changed path is on that lane's allowlist, so it only ever
widens today's filter. `tools/ci/` is serving except the release and sweep
scripts named in the script, their `test_` twins and `tools/ci/testdata/`; a new
script is serving until someone lists it. A missing or unknown base, a failed
diff and an empty diff are all serving.

The classifier is in shadow mode. On every pull request and merge group,
`pr_tier_scope.sh` reads it from the default branch and logs one line (and
appends it to the job summary):

    serving path: serving=true nginx_sys: would_run=true today_runs=false(differs) apache_sys: would_run=true today_runs=false(differs) paths=3 first_serving=net/...

Nothing reads the result: which jobs run is unchanged. The line marks a lane
where the rule differs from today's filter with `(differs)`.
`tools/ci/test_serving_path.sh` covers the rule with fixtures, keeps the copy of
today's lists in sync with the `Diff against the base commit` step, checks that
every docs-lane path is off the serving path, and asserts that no `tools/ci/`
script the lanes reach (comment lines excepted) is on the not-serving list.

## Required checks

A check from a called workflow is named `<caller job> / <job name>`, so after
the caller switch the required checks are: `pr / Guards (security gates,
console drift, placement, pytest exit, bazelrc, git_repository, PR policy)`,
`pr / Blocking Dep Scan (npm)`, `pr / Browser client-JS tests`,
`pr / Console SPA tests`, the inline `License audit (Apache RAT)`,
`Public-tree hygiene gate` and `CI tooling self-tests`, and `CI gate`.

The full tier's jobs are named `full / <job name>` (for example
`full / Linux Build`). They run only on a push to `master` (see "The full
tier" for `FULL_TIER_TRIGGER`), a dispatch with `full: true`, a labelled
pull request or the nightly, so none of them is a required check, and
neither is `Full tier scope`, which runs on a push only; `CI gate` covers
them whenever they run.

`ci.yml` runs in the concurrency group `ci-<ref>-run` for every event except
`workflow_dispatch`, which runs in `ci-<ref>-dispatch`. A candidate dispatch
therefore never replaces, and is never replaced by, the push run of the same
ref. A running run is cancelled only for a pull request, but a newer pending run in
the same group still replaces an older pending one.

Not listed individually: `pr / Dependency Scan (report-only)` (findings and a failed download never fail
the build), `pr / Console bundle (built from source)` (its failure fails the `pr`
call and with it `CI gate`, and skips the console tests and the build runner
legs that need it; the release gate requires it by name) and the path-filtered jobs (`pr / Repo signing key embedded`,
`pr / Serf stays removed`, `pr / Completeness gate (every C++ dep annotated)`,
`pr / CVE scan vs committed snapshot (per-PR, offline)`,
`pr / Upgrade rehearsal plan (version + distro matrix)`, `pr / Fuzz smoke (deterministic replay plus 60s libFuzzer)`), which are skipped on
a pull request that does not touch their paths, among them the changed-port
system tests and the two `HTML cache conformance (changed port)` jobs. The
hosted `pr / HTML cache conformance ran where the system tests ran` check is
not path-filtered; it runs on every event. The release
lane's gate (`tools/ci/ci_release_gate.sh`) requires the changed-port system
tests and both conformance jobs by name. `CI gate` treats `skipped` as
fine and fails on any other non-success result, so it covers all of them.
Switch the required checks in the repository ruleset in the same change that
merges the caller.

## Trying a pipeline change on the build runners: `ci-dev`

A change to a reusable workflow does not reach the build runners from its own
pull request (the callers pin `@master`). To exercise it before merge:

1. Push the change to the `ci-dev` branch:
   `git push --force origin HEAD:ci-dev`. Push `ci-dev` only from a branch
   based on the current `master`, so it carries the queue and event guards.
2. Dispatch the `CI (ci-dev)` workflow (`ci-dev.yml`) from the Actions tab or
   with `gh workflow run ci-dev.yml --ref ci-dev`. It calls `pipeline-pr.yml@ci-dev`.
   Use `--ref ci-dev` (in the Actions tab, pick the `ci-dev` branch): both
   jobs of `ci-dev.yml` run only when `github.ref` is `refs/heads/ci-dev`, and
   are skipped on any other ref, where its `ref-check` job fails the run. To run the full tier as well,
   set the `full` input: `gh workflow run ci-dev.yml --ref ci-dev -f full=true`
   (or tick `full` in the Actions tab). The `full` job then calls
   `pipeline-full.yml@ci-dev`.
3. When it is green, merge the pull request as usual.

The `ci-dev` workflow is latest-wins: its concurrency group cancels the run in
flight when a newer one is dispatched, so only the newest dispatch finishes.
The `ci-dev` branch is shared and disposable; whoever pushes it last owns the
next dispatch.

## The public-tree hygiene gate

`tools/ci/check-public-hygiene.sh` runs in the `Public-tree hygiene gate` job
in two passes over the tracked tree. The first pass applies
`.github/hygiene-rules.txt` (private vocabulary and identifiers). The second
pass applies `.github/hygiene-credential-rules.txt` and refuses credential
literals:

- **securestring-literal**: PowerShell `ConvertTo-SecureString` with a quoted
  string literal and `-AsPlainText` (any argument order, or via the pipeline).
  A variable or `$env:` argument passes.
- **pscredential-literal**: `PSCredential(` or `New-Object ... PSCredential
  -ArgumentList` with a quoted literal password argument, and the `-Password`
  cmdlet parameter with a quoted literal (PowerShell files).
- **secret-assignment**: a name ending in `password`, `passwd`, `secret`,
  `token`, `api_key` or `apikey` (any case; `ADMIN_PASSWORD`, `$AdminPassword`
  and `GITHUB_TOKEN` count, `password_file` does not) assigned a quoted string
  of 8 or more characters, in shell, PowerShell, YAML, Python and JSON files.
  Obvious placeholders pass; they are anchored `placeholder` entries in the
  rules file (`changeme`, `example`, `placeholder`, `dummy`, `test`,
  `replace` optionally followed by a separator and more text, runs of `x`,
  `<...>`, `%...%`, `your-...`, `secret` itself, `${{ ... }}`) plus variable
  references in double quotes (`${NAME}`, `$env:NAME`, `$NAME`). The gate
  refuses empty entries and fails if the set matches a canary value.
- **private-key-header**: `-----BEGIN ... PRIVATE KEY-----` headers.
- **token-shape**: GitHub (`gh[pousr]_` and `github_pat_`), AWS (`AKIA`),
  Slack (`xox[baprs]-`) and Google (`AIza`) token shapes.

The report names `path:line` and the rule class, never the matched text.

Allowlisting, for fixtures that intentionally hold fake secrets only: add an
`allow-path` entry (with a comment saying why) to the
credential rules file (the exact path of one tracked file: no glob
characters, no directory; the gate refuses anything else and lists the active
entries in its output), or put the marker `hygiene-allow-credential` on the
line itself, for example in a trailing comment.

Known gaps: unquoted YAML values, `.env` files and Dockerfile `ENV` lines are
not scanned, and a secret's NAME in a Kubernetes or Helm value (for example
`secret: "some-secret-name"`) can be a false positive; the line marker is the
escape hatch. File names containing a colon break the `path:line` report. The
self-test for this pass is
`tools/ci/test_check_public_hygiene.sh`; it builds its fixtures at run time.

## The workflow-shape gate

`tools/ci/check-workflow-shape.sh` runs in the `Public-tree hygiene gate` job
and fails the build when the shape breaks:

- **(a)** no workflow uses `pull_request_target`;
- **(b)** a workflow with any trigger other than `workflow_call` is a caller:
  its jobs only `uses:`
  `We-Amp/mod_pagespeed/.github/workflows/<file>.yml@master` or `@ci-dev`,
  with no `runs-on` or `steps`, except an aggregate or hosted-only job on a
  hosted label. Files listed in `tools/ci/workflow-shape-allowlist.txt` (with
  a reason each) are exempt from this rule only;
- **(c)** no local reusable-workflow reference (`uses: ./.github/workflows/...`);
- **(d)** in a reusable workflow every `runs-on` is a hosted label
  (`ubuntu-latest`, `ubuntu-24.04`, `ubuntu-24.04-arm`, `windows-2022`,
  `macos-15`, `macos-latest`) or exactly the routing expression with a
  runner class, and a job routed by the expression carries one of the four
  guards verbatim (the first one optionally narrowed by a `changes` path
  filter);
- **(f)** a reusable workflow has a top-level `permissions:` block with no
  write access, and a `write` permission at job level is allowed only on a
  job with a hosted `runs-on`;
- **(slsa)** the one reusable workflow from outside this repository is the
  SLSA project's generic provenance generator,
  `slsa-framework/slsa-github-generator/.github/workflows/generator_generic_slsa3.yml@v<X.Y.Z>`.
  It is referenced by its version tag, not a commit (the generator verifies
  its own ref and refuses a commit SHA), only from the release lanes
  (`pipeline-release-module.yml`, `nginx-org-rebuild.yml`), and always with
  `upload-assets: false`, so the provenance reaches a release only through
  the lane's own `create-release` job. Its jobs run on GitHub-hosted
  runners, so the call job may hold the permissions they declare (an
  exception to (b) and (f)); it is passed no secret;
- **(queue-route)** in `pipeline-pr.yml`: the `changes` job holds the step
  `Decide the runner route` right after `Decide the fleet scope`, in exactly
  its spec text, and publishes `route`; no other job defines a `route`
  output; every build runner job lists `changes` in its `needs:` (by exact job name), fleet-only jobs carry the fleet-only queue guard (the route term), only `lock-push` may hold a write permission (with its pinned `if:`), no `id-token` appears, and its
  `runs-on` (and, for `iis-sys-tests`, its `if:`) is the queue form with the
  route term (the old form is rejected there);
- **(queue-guard-reads-default-branch)** in `pipeline-pr.yml`: the `changes`
  job holds the merge-queue guard step (`Classify the merge group`, `id: queue`) as the third of three fixed steps
  after the checkout step (after the push-ref and token-dispatch refusal
  steps; the checkout sets no `env:`), with fixed keys (compared unquoted), `if:`,
  `run:` block (the classifier is read from `origin/${DEFAULT_BRANCH}` with
  `git show`) and only the guard's own env keys; no other line names the
  script in any spelling, and the job has no glob, `find`, `source` or
  `GITHUB_ENV` write under `tools/ci/`; `BASH_ENV`, `PATH`, `GIT_DIR`, `GIT_WORK_TREE` and `GIT_CONFIG*` are not
  set at workflow level or in that job; `vendor` has `needs: changes` and
  either no `if:` or exactly `if: ${{ needs.changes.outputs.fleet == 'true' }}`
  (see "Merge-queue runs");
- **(fleet-scope)** in `pipeline-pr.yml`: the `changes` job holds the step
  `Decide the fleet scope` right after the merge-queue guard step (so before
  the path-filter diff), in exactly its spec text (comment and blank lines
  aside): it decides `merge_group` and `workflow_dispatch` inline and reads
  `tools/ci/pr_tier_scope.sh` from `origin/${DEFAULT_BRANCH}`. The job
  publishes `fleet` and `heavy` from that step, and no other line names the
  script (see "CI_SCOPE: the fleet scope of the PR tier");
- **(event-guard)** every reusable workflow with a fleet `runs-on` holds the
  `event-guard` job in its fixed text, with the per-pipeline `ALLOWED` and
  `ALLOWED_REFS` lists (for `pipeline-full.yml`: `push workflow_dispatch
  pull_request schedule`, and no other event), and every fleet job reaches it
  (see "Merge-queue runs");
- **(container-name)** within each workflow file, the literal prefix of a
  container name (the text of a `NAME=` assignment or a `--name` value up to
  the first `$`, quote or space) belongs to one job: two jobs with one prefix
  could remove each other's containers when they run on the same Docker
  daemon. The rule sees
  only names written as `NAME="<literal>…"` or `--name <literal>…`, so a
  workflow job names its containers in one of those two forms (a name held in
  another variable, or starting with a variable, is not checked);
- **(e)** `.github/` and `tools/ci/` carry no LAN address literals, no
  `.home` names, no `:9090`, no `self-hosted` and none of the retired runner
  label words (the bare word `pool` is only checked under `.github/`, because
  IIS application pools are named in the Windows scripts).

The gate is line-oriented: `runs-on` and the guard must each fit on one line.
Fixtures live in `tools/ci/testdata/workflow-shape/`; run
`tools/ci/test_check_workflow_shape.sh` after changing the gate.

## Runner group policy entries

The runner group that serves the build runners admits only the workflows
listed in its "selected workflows" policy; a job from any other workflow file
or ref queues and never starts. One entry per reusable workflow that can
reach the build runners, added in the change that gives the workflow its
first such job:

```text
We-Amp/mod_pagespeed/.github/workflows/pipeline-pr.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/pipeline-pr.yml@refs/heads/ci-dev
We-Amp/mod_pagespeed/.github/workflows/pipeline-full.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/pipeline-full.yml@refs/heads/ci-dev
We-Amp/mod_pagespeed/.github/workflows/pipeline-nightly.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/pipeline-release-module.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/pipeline-tidy-sweep.yml@refs/heads/master
```

The release lane has no `ci-dev` entry: it only runs from `master`.

The two gates above need an entry each, in the same form, in the change that
first calls them from a release workflow:

```text
We-Amp/mod_pagespeed/.github/workflows/gate-iis-msi-upgrade.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/gate-iis-msi-upgrade.yml@refs/heads/ci-dev
We-Amp/mod_pagespeed/.github/workflows/gate-cpanel-smoke.yml@refs/heads/master
We-Amp/mod_pagespeed/.github/workflows/gate-cpanel-smoke.yml@refs/heads/ci-dev
```

Callers (`ci.yml`, `ci-dev.yml`, `nightly.yml`, `sweep-queued.yml`, `infra-classify.yml`, `release.yml`) never get an entry.
