<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->

# Module release lane

The release of the module packages (Apache, nginx and IIS modules, with the
optimizer packages they are released with, and the native pair of the ASP.NET
Core sidecar) runs as one reusable workflow,
`pipeline-release-module.yml`, called by `release.yml`. This page describes
the lane, how to try it without releasing anything (a dry run), and the
contract of the files it produces. How the lane fits the other pipelines is in
`docs/ci/pipelines.md`; the runner environment is in
`docs/ci/runner-environment.md`.

The lane has two halves in one workflow.

- **Build and validate** (every run, a dry run included): build every package,
  the Windows installer and the sidecar pair (tested with the sidecar's suite,
  live nginx included), run the package smokes, the security gates, the
  unit tests, the two CI gates and the two release gates on the Hyper-V
  class (installer upgrade, cPanel), and end in one run artifact with the asset
  set, `SHA256SUMS` and `manifest.json`. A dry run signs nothing, creates
  nothing and uses no secret.
- **Sign and release** (a real run only, `dry_run` false): in jobs of the
  protected `release` environment on hosted runners, sign the Windows
  binaries and the installer, sign `SHA256SUMS`, and create the GitHub
  release, with the SLSA provenance of the set (`multiple.intoto.jsonl`).
  These are the only jobs that hold a secret or a write token, apart from the
  `provenance` call (below, real runs only), whose upload job is never run.

## Tags and versions

The lane releases a tag `module-v<version>`:

| Tag | Meaning |
|---|---|
| `module-v1.19.0` | a release |
| `module-v1.19.0-rc.1` | a release candidate: built and validated, flagged `prerelease: true` in the manifest, and never to be taken up by a consumer |
| `module-v1.19.0-rehearsal.7` | made up by the weekly rehearsal (see "The weekly rehearsal"); never pushed as a tag |

The version has the form `X.Y.Z` with an optional `-prerelease`. Build
metadata (`+r1` and similar) is refused: a new build of the same sources gets
a new tag. The tags of the product line (`v2.4.0`) and of the optimizer
(`optimizer-v1.19.0`) never match `module-v*`, so a tag selects exactly one
lane.

The module version comes from the tag alone. The tree carries the module
version in `net/instaweb/public/VERSION`; the `vendor` job stamps the tag's
`MAJOR`, `MINOR`, `BUILD`, `PRERELEASE` and `LASTCHANGE=1` (the package
revision) into the copy every build starts from, with
`tools/ci/release_version.sh`. The packages therefore carry `1.19.0` (or
`1.19.0~rc.1`, the dpkg and rpm spelling of a pre-release), taken from the tag
rather than from the tree. The pinned optimizer release (`install/debian/optimizer-pin.json`)
must be `optimizer-v` plus the same version, and its cache library must be the
one this tree links: the `optimizer-fetch` job refuses a pin that is not. The
one exception is a module-only release, which the pin opts into explicitly
(see "Module-only releases" below).

In a dry run the optimizer release paired with the version cannot exist yet.
The `optimizer-fetch` job then accepts the pinned optimizer tag as it is, emits
a warning naming both versions, and the package build and `validate` use the
pinned version: the Apache packages must depend on, and the optimizer packages
must have, the pinned version instead of the tag's. A real run keeps the hard
failure: the pin must be `optimizer-v` plus the tag's version, unless the pin
records a module-only release.

The tag must exist, and its commit must be reachable from `master`. The ref
guard (`.github/actions/ref-guard`) refuses any other ref and any event but a
tag push or a manual dispatch, for a dry run as well.

### One version from 2.5.0 on, and the cut sequence

From 2.5.0 the module and the optimizer release one number: the module
version must equal the optimizer's `VERSION.txt` at the pinned
`optimizer_commit` (`tools/ci/check_module_optimizer_version.py`, run by
`optimizer-fetch`). The 1.15.0 to 1.19.0 packages were cut before this lane
existed and carry no `module-v` tag or GitHub release; the only tags on the
old numbering are the lane's dry runs, `module-v1.19.1-pre.1` and `-pre.2`
(where the 1.19.0 packages paired with `VERSION.txt` 2.4.0). Those are below
2.5.0 and pass with a notice. While the pin does not yet name the
optimizer tag this release needs (only possible in a dry run, see above), a
mismatch is a warning, shown as an annotation and in the job summary. Once
the pin names the paired tag, a mismatch fails, a dry run included; such a
dry run says so in a `::notice::` (the pin is final, so the check is as
strict as in a real run) and names the way to rehearse an unfinished pair: a
dry-run dispatch of a `module-vX.Y.Z-pre.N` tag for the version being cut.

A `-pre` dry run never runs that check: its optimizer tag is
`optimizer-vX.Y.Z-pre.N`, which the pin never equals, so the lane passes
`--dry-run` and the guard ignores a `-pre` tag. The **pair rehearsal**
(`.github/workflows/pair-rehearsal.yml`, `tools/ci/pair_rehearsal.sh`) runs
the real tag's checks against the candidate before the tag is pushed: the pin
names `optimizer-vX.Y.Z`, the pinned commit's `VERSION.txt` equals `X.Y.Z`
(strict, no `--dry-run`), and both halves link one cache library commit. Given
the run id of the lane's dry run (`dry_run_id`; without it the summary says the
evidence was not checked), it reads that run, read only, and requires: the
`Release` workflow, completed and successful, a dispatch; its version job says
it was a dry run of exactly the given tag at the tag's commit (so a run of
`-pre.1` does not pass for `-pre.2`); the optimizer fetch passed; of the
Debian and of the RPM install-and-serve smoke jobs, one variant (self-hosted
or hosted) passed and the other was skipped; and `Sign SHA256SUMS` and
`Create the GitHub release` exist and were skipped. The attempt number it
read is printed. For a final tag that does not exist yet (`module-vX.Y.Z` or
`module-vX.Y.Z-rc.N`) the evidence is a candidate run instead
(`candidate_run_id`, exclusive with `dry_run_id`). The run is read through the
Actions API and must be of this repository, of `release.yml`, a dispatch on
`master`, completed and successful, titled exactly
`Release <tag> candidate dry run @ <head_sha>`, with a successful
`candidate-seal` job. Its `head_sha` is the commit that is checked out and
rehearsed, not a tag. It is dispatch only, hosted and read-only, with no
environment, secret or write permission; `tools/ci/test_pair_rehearsal_shape.sh`
fails if that changes. It does not prove the public package repository
metadata or signatures, the shared-cache check (which installs from the public
repository), the optimizer lane's own handling of a `-pre` tag, or anything a
real run only does (signing, publishing).

Dry-run tags are `module-vX.Y.Z-pre.N`, where `X.Y.Z` is the version being
cut (for example `module-v2.5.2-pre.1`). Do not cut new
`module-v1.19.1-pre.N` tags: the upgrade rehearsals map 1.19.1 to cache
generation v2 (`CACHE_GEN3_SINCE=2.5.0`) while `master` ships a later drop-in,
so such a rehearsal checks the wrong directory. The existing
`module-v1.19.1-pre.1` and `-pre.2` stay on the remote as records. A pushed
`-pre` tag is a real run like any other tag (it is released as a GitHub
pre-release), so from 2.5.0 on it is checked like a release candidate: its
`X.Y.Z` core must equal `VERSION.txt`.

**The pin pair must link one cache library.** `check_optimizer_pin_pair.py`
refuses a module whose cache library commit differs from the one the pinned
optimizer commit builds, because such a pair disagrees on the cache volume's
format and the module would not attach to the daemon's volume. Do not weaken
the check; move the pin. A release that changes the cache library is cut in
this order: tag the optimizer release (its own lane refuses a tag that is not
its `VERSION.txt`); record its tag, commit and the hash of its `SHA256SUMS`
in `install/debian/optimizer-pin.json` and bump `%global mps_version` in
`packaging/cpanel`; then tag the module.

**The console snapshot at the freeze.** The release-readiness audit runs
`bash pagespeed/system/console/check-no-drift.sh --require-fresh` on the
freeze commit. When it fails, a `chore(console): refresh bundle snapshot`
pull request (`pagespeed/system/console/build.sh` with no stamp variable
set, then the bundle and its srchash committed) lands before the tag is cut:
the lane's `vendor` job refuses a tag whose snapshot is stale or carries a
version stamp, a candidate run and a dry run of the tag included.

### Module-only releases

A module-only release, one that changes only the module, does not
need an optimizer release of its own: it can ship with the optimizer release
that is already out, and its packages then depend on that version. The cut
pull request opts in by adding one field to `install/debian/optimizer-pin.json`,
naming the module version it is for, next to a pin that keeps naming the
released optimizer:

```json
  "tag": "optimizer-v2.8.1",
  "unpaired_for": "2.8.2",
```

The field is part of the tagged tree, so whether a release shipped paired or
not is recorded with its commit; a pin without it is paired, and a pin that
merely names an older release is still refused. It is bound to one version:
a later cut (2.8.3, 2.9.0, 3.0.0) that leaves it in place fails with a message
to move the pin and drop the field, or to set the field to the new version
for another module-only release. The `version` job reads the
pin at the commit being built and decides with `tools/ci/optimizer_pin_pairing.py`
(output `pair_unpaired`). For a final version `X.Y.Z` with `unpaired_for`
`X.Y.Z` the pin must name a final optimizer release `optimizer-vA.B.C` older
than `X.Y.Z`; a pin that names the version's own pair (drop the field), a
newer release, a pre-release or a placeholder fails the run, and so does a
field that is not a final version, or names another one. `optimizer-fetch`
also fails the run when an optimizer release `optimizer-vX.Y.Z` exists: the
cut then pins it. For a pre-release version (an rc, a rehearsal, a `-pre` dry run)
the field does not apply and the rules above decide, with a notice.

In a module-only release everything else is checked as for a paired one,
against the pinned release: `optimizer-fetch` verifies its `SHA256SUMS`
against the pin and every package against `SHA256SUMS`, refuses a pinned
release that is a draft or a GitHub pre-release, requires the pinned
commit's `VERSION.txt` to equal the pinned version
(`check_module_optimizer_version.py --pinned-version`) and the cache library
to be the one this tree links. The `vendor` job writes `optimizer-pair-version`,
so the deb and rpm packages (el8 and el10 included) depend on
`pagespeed-optimizer (= A.B.C)`, and `validate` asserts that and that the
included optimizer packages carry `A.B.C`. The release ships the pinned
optimizer's packages, `manifest.json` names the pinned tag as
`optimizer_tag`, and the release notes name it as the version the module
packages depend on. A candidate of the release behaves the same, so an
adopting real run takes over packages built against the pinned version; the
pair rehearsal applies the same rule. The next paired release moves the pin
and drops the field.

## Running it

A push of a tag matching `module-v*` runs the lane with `dry_run` false. A
manual dispatch takes the tag and `dry_run` (default true):

```text
gh workflow run release.yml -f tag=module-v1.19.0 -f dry_run=true
gh run list --workflow release.yml --limit 1
gh run download <run id> -n release-assets -D release-assets
```

The two differ only in the `dry_run` output of the `version` job: with
`dry_run` true nothing is ever signed or created, and the installer is built
from the unsigned binaries. A dry run builds and validates everything and runs
the gates (a gate that needs the Hyper-V class is skipped while the fleet is
off), so it is the way to find out whether a tag will go through. The two CI
gates (`systest-gate` and `ci-release-gate`, see "The CI gates") report their
verdict and let a dry run continue; on a real run a red verdict stops the
release.

The order of a release is: dispatch `ci.yml` with `full=true` on the candidate
commit (while it is the tip of `master`), then the gates, then the tag. A push
run of `master` is not evidence for the full tier, so the dispatch comes
first; the gates wait for it while it is still running:

```text
gh workflow run ci.yml --ref master -f full=true
```

Runs of one tag are serialized by the caller (`release.yml`), and a release
always runs out: it is never cancelled by a newer run.

A real run also takes an input `adopt` (`auto`, the default, or `off`). With
`auto` it adopts the candidate run that the tag names (see "Adopting a
candidate run"); `off` forces the full build of the lane. The input matters to
a real dispatch only; a tag push is always `auto`, and a dry run, a candidate
and a rehearsal never adopt.

### A candidate run

A candidate run is a dry run of a release tag that does not exist yet. It
builds and checks the release the way the real run of that tag will, so no
`-pre` tag has to be pushed to find out whether a version will go through:

```text
gh workflow run release.yml --ref master -f tag=module-v1.19.0 \
  -f dry_run=true -f candidate=true -f sha=<40-character master tip>
```

The guard accepts it only as a manual dispatch on `refs/heads/master` with
`dry_run` true, for a tag that is not on the remote and that is `X.Y.Z` or
`X.Y.Z-rc.N` (a `-pre` or `-rehearsal` version is refused), with `sha` equal to
the commit the run is dispatched at. Every job checks out that commit. The
run is titled `Release <tag> candidate dry run @ <sha>`; GitHub computes the
title from `run-name` when the run is created, so it is a value no job can
write.

The `version` job gives a run a `build_profile`: `release` for a real run and
a candidate, `rehearsal` for a plain dry run. What is built and checked follows
the profile (the version stamps, the optimizer pair, the strictness of the pin
and version checks, whether the `fleet-hyperv` gates must have run). Whether
anything is signed follows `dry_run`, and the CI gates' strictness too. A
candidate therefore stamps the final version, has no `optimizer-pair-version`
file, fails on a pin that is not the version's pair (for `-rc.N` the pair does
not exist, so the pin is taken as it is, in a real run too; a module-only
release takes the pin and writes the file, see above), builds the cPanel
packages and requires the three gates to have run. It never enters the `release`
environment: each of those jobs carries both `dry_run == 'false'` and
`candidate != 'true'` in its `if:`, which `tools/ci/check-workflow-shape.sh`
enforces, and the environment's tag policy would refuse a run on `master` in
any case.

A change to the conditions of the lane's jobs is checked by comparing the job
graph before and after with `tools/ci/release_job_graph.py` (`compare OLD NEW`
renders every job with its `needs` and its `if:` for a plain dry-run dispatch
and a tag push; the two renderings must match job for job, apart from jobs
that are new). The caller pins the lane to `master`, so a branch cannot be
dispatched before it is merged.

#### The seal

After `validate`, the `candidate-seal` job (hosted, no environment, no secret)
lists the artifacts of its own run through the Actions API, which is the
source of names, ids and digests (matrix jobs do not aggregate outputs). It
keeps the artifacts on the allowlist of `tools/ci/release_adopt.py` (the
`asset-*` files, `rehearsal-ea4-el9` and `rehearsal-ea4-el8`,
`unsigned-windows`, `msi-old`, `stock-el8`, `testdata-oldpkgs-*` and
`release-assets`), fails on a missing allowlisted
name and on any name that is neither sealed nor on the not-sealed list (`tree`,
`tree-sidecar`, the per-distro nginx legs, `debug-*`,
`testdata-sidecar-results-*`, `msi-unsigned`, `asset-windows`,
`rehearsal-ea4-el10`), downloads each
by id, checks the zip against the API digest and records the hash of every
file. `candidate-seal.json` (schema 2: `candidate`, `dry_run`, `tag`,
`version`, `build_sha`, the artifact list and the hash of `SHA256SUMS`, and
additively the legs of the two nginx plan jobs as `plans` and the hash of the
pinned optimizer release's `SHA256SUMS` as `optimizer_sums_sha256`, which
`optimizer-fetch` outputs after it verified the file against the pin) is
uploaded as `candidate-seal`. The job refuses to seal when the run's own
title or commit disagree with the version job. A release candidate version
ships no cPanel package: in place of the three `asset-ea4-*` it must hold
`rehearsal-ea4-el9` and `rehearsal-ea4-el8`, which its cPanel gates test and
an adopting run copies for them (its `validate` downloads and re-hashes them);
a final version holds no `rehearsal-ea4-*` and a pre-release no `asset-ea4-*`,
and the seal refuses either. Transition: an `-rc.N` candidate run started
before this rule reached `master` has no `rehearsal-ea4-*` and fails its seal
(run a new candidate), and a pre-release tag on a commit from before it builds
no `rehearsal-ea4-*`, so its cPanel gates fail at the package download (tag a
newer commit).
In a candidate
run every sealed artifact is kept 14 days (`tree` stays at 3).

The artifacts API of a run spans all attempts, so a job that uploaded in an
attempt and again after "Re-run failed jobs" leaves a name listed once per
attempt. A not-sealed name may be listed more than once and is ignored (only
`candidate-seal` must be unique). A sealed name is resolved to one copy: the
producing job is read from the pipeline file (the job whose upload step names
it, with `env.*` and `matrix.*` in the name resolved; a fleet job and its
hosted twin are one producer group, and the one that succeeded in the latest
attempt counts), and the copy created between that job's `started_at` and
`completed_at` in the `filter=latest` job list is the one sealed. The seal
and `verify` refuse a sealed name whose producer cannot be determined, whose
window holds no copy, or whose window holds more than one. Copies of older
attempts lie outside the window and are ignored.

### Adopting a candidate run

A real run does not rebuild what a green candidate run already built and
tested. The lead names the candidate in the annotated tag, as three trailers
of the tag message:

```text
Release-Candidate-Run: <run id of the candidate>
Release-Candidate-SHA256SUMS: <sha256 of the candidate's release-assets SHA256SUMS>
Release-Candidate-Seal: <sha256 of the candidate's candidate-seal.json>
```

The tag object is then an immutable record of which bytes may be published.
A tag without the trailers (or a lightweight tag) names no candidate, and the
run is the full build of any other real run, job for job. A tag with only some
of the trailers fails. `adopt=off` on a real dispatch ignores them.

The `adopt` job (hosted, no environment, no secret, a read-only token, code
from `master`) reads the trailers from the tag object (`git cat-file tag`),
takes this run's lane commit (its `referenced_workflows` entry for
`pipeline-release-module.yml`), start time and triggering actor from the
Actions API, and runs `release_adopt.py verify` (below). On success it copies
the candidate's artifacts that the remaining jobs read into this run under the
same names (`overwrite`, 14 days), reads each copy back and records the result
in `adopt-binding.json`, which it uploads as `adopt-binding`. Its outputs are
small: `adopted`, `candidate_run`, `candidate_attempt`, `binding` (`run <id> ·
seal <12 hex> · SHA256SUMS <12 hex>`), `binding_id` and `binding_sha256`. The
step summary prints the binding. The download uses the job's own token
(`actions: read`) with the candidate's run id.

In an adopting run:

- the build, test, smoke, scan and vendor jobs of the lane (the adoptable group
  of `release_adopt.py schema --print`, each with its hosted twin) are skipped;
  their `-ready` joins read an adopted run as success;
- `systest-gate`, `ci-release-gate` and `optimizer-fetch` run; `optimizer-fetch`
  also compares what it fetched with the adopted `asset-optimizer` byte for byte;
- `windows-sign`, `msi-build`, `msi-sign` and the gates run as before.
  Before it reads a secret, `windows-sign` checks that `adopt-binding` hashes
  to `binding_sha256` and that the downloaded `unsigned-windows` files are the
  sealed ones; `msi-sign` checks that the installer it downloads is the one
  `msi-build` built (its output `msi_sha256`). `msi-old` is not copied: the
  adopting run's `msi-build` builds its own;
- the names of `windows-sign`, `msi-sign`, `sign-checksums` and
  `create-release` (all four approvals) carry the binding, `Sign the
  Windows binaries (adopted: run <id> · seal <12 hex> · SHA256SUMS <12 hex>)`,
  so whoever approves the job can compare it with the tag's trailers and the
  record of the candidate. The prefix is today's name. Reject the approval if
  they differ;
- `validate` runs in full. Every job it needs concluded `success` in this run,
  or was skipped here and succeeded in the sealed job list of the binding
  (hash-checked), and of a fleet job and its hosted twin exactly one succeeded
  in the candidate. It re-hashes every adopted artifact against the binding and
  requires the candidate's `SHA256SUMS` row for every adopted release file;
  only the Windows installer, `manifest.json` and `sidecar-pair.json` may
  differ, and each differing row is named. All of its other checks stay.
  `manifest.json` records the candidate as `build_run_id` and
  `build_run_attempt`, and the adopting run as `run_id`.

`check-workflow-shape.sh` keeps the lane in step with the schema: the jobs
whose `if:` has `needs.adopt.outputs.adopted != 'true'` are exactly the
adoptable group, and a job without that condition downloads only artifacts the
adopting run holds (rule adopt-shape).

**Refusal.** A failed check ends the `adopt` job red, before any approval is
requested, and the step summary names the reason. Nothing is signed or
published. Recover with a new candidate and a new tag, or dispatch the real run
with `adopt=off` (a full build; the push run of the tag must have finished
first, the two share a concurrency group). A network failure while copying is
recovered by re-running the failed jobs: `adopt` overwrites and checks again.
A re-run of all jobs repeats every check, including the three-day limit.

#### What `release_adopt.py` checks

`verify` takes the repository, the candidate run id (the tag's
`Release-Candidate-Run` trailer), the tag, the tag's commit, the other two
trailers (`Release-Candidate-SHA256SUMS`, `Release-Candidate-Seal`), the
triggering actor and the lane commit of the run that adopts, and that run's
start time. The tag object itself is not read by the tool. It checks, through
the Actions API first and the downloaded bytes second:

1. the candidate run is a completed, successful `workflow_dispatch` of
   `release.yml` on `master`, in this repository, titled for this tag and commit;
2. it built the tag's commit;
3. it ran the same `pipeline-release-module.yml` commit as the adopting run;
4. its dispatcher and the user of its latest attempt are the adopting run's
   actor or on `ADMIN_ALLOWLIST`; bots are refused;
5. the `filter=latest` job listing matches the pipeline file at the candidate's
   lane commit job for job: matrix legs are expanded from the `plans` the seal
   records, of each fleet/hosted twin exactly one ran and the other was
   skipped, the release-environment jobs were skipped and `candidate-seal`
   succeeded;
6. every sealed artifact is, by the window rule of the seal, the listed copy
   with the sealed id and digest, unexpired,
   of the candidate run and commit, and the single `candidate-seal` artifact
   was uploaded by the passing `candidate-seal` job;
7. the candidate finished at most three days before the adopting run started,
   where the finish is the newest `completed_at` over the latest attempt's jobs
   (never the run's `updated_at`), and every listed job has one;
8. the seal hashes to its trailer, says `candidate: true`, `dry_run: true`
   and the API's tag, version and commit, every file of every sealed artifact
   matches the seal, and `SHA256SUMS` matches both the seal and its trailer;
9. the optimizer pin at the tag names the optimizer release that the
   candidate's `manifest.json` records, and its `sha256sums_sha256` is the
   hash of the optimizer `SHA256SUMS` that the candidate's `optimizer-fetch`
   verified (recorded in the seal).

On success it writes `adopt-binding.json` (candidate run and attempt, build
commit, tag, lane commit, trailers, the sealed job list, and every sealed
artifact with its files) and prints `run <id> · seal <12 hex> · SHA256SUMS
<12 hex>`. `--read-only` stops after the checks, writes nothing and prints the
three trailer values, so the intended commit stands in for the tag commit
before a tag exists.

`check-files` compares the files in a directory with those the binding records
for one adopted artifact; `check-needs` applies the `validate` rule to a
`toJSON(needs)` file and writes the needs it accepts; `check-sums` compares the
final `SHA256SUMS` with the candidate's rows. The signing jobs and `validate`
use them.

`upload-check` reads the artifacts that an adopting run copied into itself back
from its own artifact listing, checks each zip against the API digest and the
files against `adopt-binding.json`, and records the new id and digest.
`binding-hash` prints, and optionally checks, the hash of `adopt-binding.json`.
`schema --print` lists which jobs an adopting run skips, which always run,
which belong to the environment and which run in a real run only (outside the
environment: `provenance`); a self-test fails when a job of the pipeline file
is in none of those groups.

`seal` accepts `--plan JOB=JSON` for each plan job (`nginx-x64-plan`,
`nginx-arm64-plan`) and records them as `plans` in the seal. The key is
additive; readers of schema 2 ignore it.

### The weekly rehearsal

The lane otherwise runs only when a release is cut, so a defect in it (a
smoke fixture, a gate, a build recipe) waits for that day. Every Saturday at
06:30 UTC, after the nightly, `release-rehearsal.yml` runs the lane as a
rehearsal on the master tip. It can also be dispatched by hand:

```text
gh workflow run release-rehearsal.yml --ref master
```

The rehearsal calls `pipeline-release-module.yml` with `rehearsal: true` and
passes no secret. The guards accept it only as a `schedule` or a
`workflow_dispatch` on `refs/heads/master` with no tag, no candidate and
`dry_run` true, and a `schedule` event is refused for any other run. No tag
exists, so the `version` job makes one up from the pinned optimizer release:
`module-v<pinned version>-rehearsal.<run number>`. That is a pre-release
(`1.19.0~rehearsal.7` in the packages), so it can never be taken for a
release; the pin and version-pair checks warn as in a `-pre` dry run. It
builds the cPanel packages as `rehearsal-ea4-*` and runs both cPanel gates
on them, at the rehearsal version even when the spec carries another. The
`build_profile` is `rehearsal`, every job checks out the master commit, and
no job of the `release` environment runs (each carries
`rehearsal != 'true'` in its `if:`, enforced by
`tools/ci/check-workflow-shape.sh`). `candidate-seal` does not run either, so
a rehearsal can never be adopted by a release.

The rehearsal is red on anything that would block a release: a failed build,
smoke or gate. It is also red when the full tier has not been green on master
for 7 days. In a rehearsal `ci-release-gate` has one more step,
`tools/ci/rehearsal_fulltier_gate.sh`, which fails unless a completed
`ci.yml` dispatch (`full=true`) or `nightly.yml` run on master from the last 7
days has every full-tier job of the release gate's list green, with the same
IIS and ASan rules as in "The CI gates". Runs are found through the runs API
by their head commit and read job by job; a failed or unreadable API call
fails the gate.

A red rehearsal opens or updates one issue titled `Release lane rehearsal
red`, labelled `lane-rehearsal-red` (job `rehearsal-red` of
`release-rehearsal.yml`, which reuses `tools/ci/nightly_red_report.sh`; a
green rehearsal closes it, a re-run never does). Only the rehearsal reports:
a release run does not. While the issue is open the rehearsal has found
something a release would hit.

### What a run needs from the repository settings

- `FLEET_ENABLED` (a repository variable): `true` sends the build jobs to the
  runner classes, anything else sends them to hosted runners (see "Runners").
- The runner group policy lists
  `We-Amp/mod_pagespeed/.github/workflows/pipeline-release-module.yml@refs/heads/master`
  (`docs/ci/pipelines.md`, "Runner group policy entries"). There is no entry
  for `ci-dev`: a release only runs from `master`.
- The runner group policy also lists the two gate workflows, which run on the
  Hyper-V class (`docs/ci/pipelines.md`, "Runner group policy entries"):
  `gate-iis-msi-upgrade.yml` and `gate-cpanel-smoke.yml`, each at
  `@refs/heads/master`.
- A real run only: the `release` environment and its secrets (see "A real
  run").

## A real run

A real run is a push of a `module-v*` tag, or a dispatch with `dry_run` false.
It does everything a dry run does, and then, in this order:

1. `windows-sign` signs the Windows binaries, `msi-build` builds the installer
   from them, `msi-sign` signs the installer. The two gates test the signed
   installer.
2. `validate` checks the set, and that the Windows files carry a signature.
3. `sign-checksums` signs `SHA256SUMS`. It refuses to sign unless the
   secret holds the release signing key, fingerprint
   `411DEFDB571351D2B25AEFCC9C02B5BDCCE75313`, and then verifies
   `SHA256SUMS.asc` in a fresh keyring holding only `RELEASE-SIGNING-KEY.asc`
   from master: the signature's primary key must be exactly that fingerprint,
   with exactly one good signature and no revoked or expired key. The pin is a
   consistency check between the secret and the committed key, not an
   independent trust root: whoever can change master can change both.
   With the keyrings removed, the same job then records a build provenance
   attestation (SLSA v1, keyless Sigstore, in the GitHub attestation store)
   for every file the lane built, `SHA256SUMS` and `manifest.json`, and an
   SBOM attestation binding the SPDX SBOM to each module package; signs
   `SHA256SUMS` with cosign (`SHA256SUMS.sigstore.json`); and verifies the
   bundle and the attestations against the signer identity
   `pipeline-release-module.yml@refs/heads/master` and the release tag, as a
   user would. Its first step refuses a run whose ref (`github.ref`, which
   the certificate records) is not `refs/tags/<the tag>`, before anything is
   signed: a dispatched real run must be started with `--ref <tag>`, so the
   documented verify commands always name the tag. The subjects are chosen earlier, in `validate` (which every run executes, so a rehearsal exercises the selection and a path or name mismatch fails before a real tag) and handed over as the `attestation-subjects` artifact; this job re-checks them against its own download. The pinned optimizer packages are not attested here: their
   attestations are in the pagespeed-optimizer repository. In an adopting
   run the attestation names the releasing run; `manifest.json`, an attested
   subject, names the candidate run that built the files (`build_run_id`).
   The job holds the OIDC token (`id-token: write`) and `attestations:
   write`, never a write token to the repository contents; both callers
   (`release.yml`, `release-rehearsal.yml`) grant them, because a called
   workflow cannot get more than its caller grants, but the job's if: keeps
   a dry run, a candidate and a rehearsal out, so none of them signs or
   attests anything.
4. `provenance` (after `sign-checksums`, so after the environment's
   approval) calls the SLSA project's generic generator
   (`slsa-framework/slsa-github-generator/.github/workflows/generator_generic_slsa3.yml`,
   by version tag: the generator verifies its own ref and refuses a commit
   SHA) with the attestation subjects that `validate` chose (its output
   `provenance_subjects`, the `sha256sum` lines base64 encoded). The
   generator signs, keyless, an in-toto statement with an SLSA provenance
   v0.2 predicate and uploads it, as a Sigstore bundle, in the run artifact
   `multiple.intoto.jsonl`, nothing else: `upload-assets` is false, which
   the shape gate's slsa rule pins, so it never writes to a release. Its
   jobs run on GitHub-hosted runners and declare `actions: read`,
   `id-token: write` and, for the upload job that never runs,
   `contents: write`; the call job grants exactly those, as both callers do.
   Its if: is the one of `sign-checksums` plus that job's success: a dry
   run, a candidate, a rehearsal and a rejected approval sign nothing (the
   candidate seal would also refuse an artifact it does not know;
   `release_adopt.py` lists the job as real-run-only, so an adopting run
   expects it skipped in the candidate). GitHub still resolves the call when
   a dry run starts (a permission the caller does not grant fails the run
   there), then skips it. The generator keeps the artifact 5 days (its
   v2.1.0 setting): a `create-release` re-run after that fails at the
   download and needs `provenance` re-run first (whether a re-run attempt
   may upload an artifact of the same name again is not verified here).
5. `create-release` (which needs `provenance`) creates a draft release for
   the tag with every asset, `SHA256SUMS.asc`, `SHA256SUMS.sigstore.json` and
   `multiple.intoto.jsonl`, after `tools/ci/check_slsa_provenance.py` (from
   master; `--self-test` runs in the CI tooling job against a real v2.1.0
   bundle) has checked that the file is a Sigstore bundle (or a bare DSSE
   envelope) of an in-toto statement with an SLSA provenance predicate and
   that each of its subjects is a file of the set with its digest
   (`SHA256SUMS` included). The check is one way here: the pinned optimizer
   packages are in the set but not subjects. It then downloads the draft's
   assets and checks them against `SHA256SUMS`, then publishes it. A
   pre-release tag (`-rc.1`) produces a release flagged as a pre-release and
   not as the latest one. The release is never promoted any further: nothing
   is published to a package repository and no other repository is
   notified.

Before the first real run, someone with admin rights enters the following.

### The `release` environment

- Required reviewer: every job of the environment waits for an approval.
- Deployment branches and tags: only `module-v*` tags (and `master` for a
  dispatch).
- Only the jobs `windows-sign`, `msi-sign`, `sign-checksums` and
  `create-release` name the environment; the shape gate
  (`tools/ci/check-workflow-shape.sh`, rule g) refuses an environment or a
  secret on any job that is not on a hosted runner.

### Secrets

Entered as secrets of the `release` environment, by name. The caller
(`release.yml`) passes each by name to the lane, never all of them at once;
the jobs of the environment read the environment's value.

| Name | Used by | Content |
|---|---|---|
| `AZURE_TENANT_ID` | `windows-sign`, `msi-sign` | tenant of the Trusted Signing identity |
| `AZURE_CLIENT_ID` | `windows-sign`, `msi-sign` | client of that identity |
| `AZURE_CLIENT_SECRET` | `windows-sign`, `msi-sign` | client secret of that identity |
| `AZURE_TRUSTED_SIGNING_ENDPOINT` | `windows-sign`, `msi-sign` | Trusted Signing endpoint URL |
| `AZURE_TRUSTED_SIGNING_ACCOUNT` | `windows-sign`, `msi-sign` | Trusted Signing account name |
| `AZURE_TRUSTED_SIGNING_PROFILE` | `windows-sign`, `msi-sign` | certificate profile name |
| `PACKAGE_SIGNING_KEY` | `sign-checksums` | the armored private key of the package signing key, base64 encoded, a single secret key |
| `PACKAGE_SIGNING_PASSPHRASE` | `sign-checksums` | its passphrase |

Despite its name, `PACKAGE_SIGNING_KEY` holds the release signing key, which
signs `SHA256SUMS`; the apt and yum repositories are signed by a separate
repository key. The release signing key is the one whose public half the
consumer pins: fingerprint
`411DEFDB571351D2B25AEFCC9C02B5BDCCE75313`, published as
`RELEASE-SIGNING-KEY.asc` in the repository root (see `SECURITY.md`). A new
key is a change to that file, `SECURITY.md` and every consumer's pin together. The
release itself needs no secret: `create-release` uses the run's own token with
`contents: write`, which the caller grants and no other job of the lane has.

### Secrets precedence

The jobs of the `release` environment read the environment's values of the
secrets; the signed `SHA256SUMS.asc` of the 2.5.0 release was the first real
confirmation.

### Rerunning a real run

A run that failed or was cancelled before `create-release` published leaves at
most a draft release; re-run the failed jobs, or dispatch the tag again.
`create-release` deletes a draft of the same tag and makes it again, keeping
the tag. A published release is never reused or replaced: it makes the job
fail, and a new build of the same sources gets a new tag. Re-running failed jobs of the same run reuses that run's artifacts while they are kept; a new run rebuilds. The uploads of `signed-windows`, `msi-unsigned` and `release-assets` use `overwrite`, so a re-run of all jobs replaces them instead of failing on the first attempt's copy.

### What the corp side does after

The consumer pulls; the lane notifies nobody. On a published, non-draft,
non-pre-release release of a `module-v*` tag it downloads the assets, runs
`sha256sum -c SHA256SUMS`, verifies `SHA256SUMS.asc` against its pinned key,
compares the set with `manifest.json`, renames each file from `asset` to `name`
and builds and signs the apt and yum repositories itself. Release candidates are
never taken up.

## Jobs

All jobs have `permissions: contents: read`, except `create-release`
(`contents: write`), and only the jobs marked `release` below hold a secret.
The two CI gates read the workflow runs of this public repository, and the
optimizer fetch calls a public API, both with the job's own read-only token and
no further permission. "Pair" means the job exists as a build
runner job and as a `-hosted` twin; exactly one of the two runs, and a small
hosted `-ready` job joins them for the jobs that depend on the pair.

| Job | Class | What it does |
|---|---|---|
| `ref-guard` | hosted | enforces the ref guard (tag glob `module-v*`) |
| `version` | hosted | derives version, package version, pin tag, `dry_run`, `candidate`, `rehearsal` and `build_profile` from the tag (or, in a rehearsal, makes the tag up), and `pair_unpaired` from the pin at the commit (a module-only release) |
| `adopt` | hosted | reads the candidate trailers of the tag and, in a real run that names a candidate, verifies it and copies its artifacts into the run (see "Adopting a candidate run"); `adopted` is false in every other run |
| `vendor` | fleet-heavy, pair | vendors dependencies, stamps the module version, checks that the committed admin console snapshot at the tag is fresh (`pagespeed/system/console/check-no-drift.sh --require-fresh`; a rehearsal only warns, see `docs/ci/pipelines.md`, "Admin console bundle"), rebuilds the admin console with the release version, makes the `tree` artifact and the source tarball |
| `security-gates` | hosted | generates the SBOM for the stamped tree, then notices, VEX, grype with VEX applied on that SBOM; makes the versioned SBOM and VEX files |
| `optimizer-fetch` | hosted | fetches the pinned optimizer release and verifies it (see below); outputs the hash of the verified `SHA256SUMS`; in an adopting run compares the packages with the adopted `asset-optimizer` |
| `systest-gate` | hosted | requires a green Apache and Nginx system test of the CI run of the release commit |
| `ci-release-gate` | hosted | requires a green full-tier `full=true` CI dispatch of the release commit (see "The CI gates") |
| `linux-release-build` | fleet-heavy, pair | x64: Apache module, deb, rpm, nginx module tarball, debug files, old-version packages |
| `linux-arm64-release-build` | hosted arm64 | the same for arm64 |
| `nginx-x64-plan`, `nginx-distro-build`, `nginx-ready` | fleet-heavy, pair (plan and join hosted) | x64 nginx module packages for noble, resolute, bookworm, trixie, jammy (deb) and el9 (rpm), one matrix job per distro (the plan job lists them from the leg table; at most three at a time on the fleet); the join job `nginx-ready` takes the leg that ran of the pair, runs the symbol-leak and rpm routing gates over the combined set and hands over `asset-nginx-x64` |
| `nginx-arm64-plan`, `nginx-distro-build-arm64`, `nginx-arm64-join` | hosted arm64 | the same for arm64, one matrix job per distro (the plan job lists them from the leg table); the join job runs the gates over the combined set and hands over `asset-nginx-arm64` |
| `nginx-distro-build-el10` | fleet-heavy, pair | the el10 nginx module rpm, with the gates and a load check into the stock nginx |
| `vendor-sidecar` | hosted | the release tree of the sidecar pair, prepared on a hosted runner with the steps of `vendor` (hands over `tree-sidecar`) |
| `sidecar-pair` | hosted, always | x64: from `tree-sidecar`, the native pair of the ASP.NET Core sidecar, its gates, the Debian 11 and 12 smoke before and after stripping, the sidecar's test suite with the live nginx tests, then the release tarballs of the pair and of its debug files (see "The sidecar native pair") |
| `sidecar-pair-arm64` | hosted arm64 | the same for arm64 |
| `apache-el8-build` | fleet-heavy, pair | the stock Apache rpm built on el8 (glibc 2.28); input of the cPanel package only |
| `apache-el10-build` | fleet-heavy, pair | the stock Apache rpm built natively on el10 |
| `windows-release-build` | fleet-windows, pair | the IIS module built optimized with debug symbols, plus the pinned optimizer worker, all unsigned; hands over `unsigned-windows` |
| `windows-ready`, `ea4-ready` | hosted | join the Windows legs and the cPanel legs |
| `windows-sign` | hosted Windows, environment `release`, real run only | signs the IIS module and the optimizer worker and library from `unsigned-windows` with Trusted Signing, has Windows verify each signature, hands over `signed-windows`; in an adopting run first checks the binding and the unsigned payload, and its name carries the binding |
| `msi-build` | hosted Windows | builds the installer with WiX from the signed binaries (a dry run: the unsigned ones), its ProductVersion `MAJOR.MINOR.BUILD.<release.yml run number>` so a rebuild of the same version upgrades the installed one, and the older installer the upgrade gate starts from; hands over `asset-windows` (a dry run) or `msi-unsigned` (a real run) and `msi-old` |
| `msi-sign` | hosted Windows, environment `release`, real run only | signs the installer, has Windows verify the signature, hands over `asset-windows`; in an adopting run first checks the installer against `msi-build`'s output, and its name carries the binding |
| `gate-iis-msi-upgrade` | fleet-hyperv (a reusable workflow of this repository) | installs the installer in a clean IIS guest (an upgrade over the older installer), smoke-tests and uninstalls it |
| `gate-cpanel-smoke-el9`, `gate-cpanel-smoke-el8` | fleet-hyperv (the same, one job per operating system) | installs the cPanel package in a clean cPanel guest and smoke-tests it; a pre-release is tested like a release, with the `rehearsal-ea4-*` package |
| `unit-tests` | fleet-heavy, pair | unit tests of the optimized build with redis and memcached containers |
| `package-smoke-deb`, `package-smoke-rpm` | fleet-heavy, pair | install, upgrade over a synthetic old version, version header, removal, in a Debian and a Rocky container |
| `package-smoke-nginx` | fleet-heavy, pair | the from-source nginx smoke with the module tarball |
| `package-load-check-nginx` | fleet-heavy, pair | loads each x64 package into the stock packaged nginx of its distro |
| `package-load-check-nginx-arm64` | hosted arm64 | the same for arm64 |
| `package-smoke-nginx-packaged` | fleet-heavy, pair | installs each x64 package into its stock nginx and runs the nginx test suite |
| `ea4-build`, `ea4-el10-build` | fleet-heavy, pair | the cPanel (EasyApache 4) packages for el9, el8 and el10, unsigned |
| `vendor-ready`, `linux-ready`, `nginx-ready`, `el8-ready`, `el10-ready` | hosted | join the two legs of a pair (`nginx-ready` also gates and hands over the x64 nginx set, see above) |
| `validate` | hosted | writes `sidecar-pair.json` from the two sidecar tarballs, builds and checks the asset set (the installer included), checks the signatures at the job boundary in a real run, asserts that every Linux module (Apache deb, rpm, el10 rpm and standalone `.so`; nginx tarball, deb and rpm; cPanel rpm; x64 and arm64) carries the short release commit stamp next to the module version (`tools/ci/assert_release_stamp.sh`, a dry run included), writes `SHA256SUMS` and `manifest.json`, uploads `release-assets`; in an adopting run applies the adoption rule above |
| `sign-checksums` | hosted, environment `release`, real run only | signs `SHA256SUMS` with the package signing key (detached, armored: `SHA256SUMS.asc`), pinned to the release signing key's full fingerprint and verified against `RELEASE-SIGNING-KEY.asc` from master; then, keyless, records the build provenance and SBOM attestations of the module's files and signs `SHA256SUMS` with cosign (`SHA256SUMS.sigstore.json`), and verifies both as a user would |
| `provenance` | the SLSA generator's GitHub-hosted jobs, real run only, after `sign-checksums` | the keyless SLSA provenance of the attestation subjects, as the run artifact `multiple.intoto.jsonl` (never uploaded to a release by the generator) |
| `create-release` | hosted, environment `release`, real run only | checks the SLSA provenance against the set, creates the GitHub release as a draft with every asset, checks the draft against the set, publishes it |

A gate workflow can succeed without testing anything: it skips when its guest
is not provisioned. So
each gate workflow exposes an output `ran`, true only when the smoke actually
executed. In a real run `validate` requires every gate to have succeeded and
the installer gate and both cPanel gates (a pre-release tag included) to have
reported `ran` true. The gates run only while `FLEET_ENABLED` is `true`, so a
real release needs the fleet enabled at that moment and the guests provisioned.
A dry run accepts a skipped gate and warns that it is unproven, but fails on
a gate that succeeded without running its smoke while `FLEET_ENABLED` is
`true` (a real run would fail on it). A missing `ran` output counts as false.

Not done here on purpose: the publication of apt and yum repositories (the
consumer pulls the release assets, see below), the signing of debs and rpms
(the consumer signs the repositories it builds), and any notification of
another repository.

### Fetched from outside the repository

All of it is public and read only, and needs no credential:

- the canonical product facts file of the optimizer repository, at vendoring
  time, because the admin console build checks its synced copy against it;
- the pinned optimizer release: the commit named in the pin file (its
  `MODULE.bazel`, for the cache library check), and the release assets of the
  pinned tag. The hash of the release's `SHA256SUMS` must equal the pin. Only
  the package files are fetched, picked by name from that list (every `.deb`,
  every `.rpm` and the `-win-x64.zip`; at least one deb and one rpm, the zip
  is optional), and each must match `SHA256SUMS`. Other files of the
  optimizer release (a signature, metadata) are neither fetched nor shipped
  with the module. The API call carries the job's own
  read-only token, to avoid the rate limit of shared runner addresses; the
  downloads carry none;
- the dependency sources named in the Bazel files;
- container images from Docker Hub, by tag and not by digest (the base images of
  the dev image, of the distro builds and of the smokes: Ubuntu, Debian,
  AlmaLinux, Rocky Linux, Alpine, redis and memcached). The images of the
  sidecar pair are the exception: the Ubuntu 20.04 build image, the Debian 11
  and 12 smoke images and the .NET 8 and .NET 10 SDK images (from
  mcr.microsoft.com) are pinned by digest in `tools/ci/release_sidecar.sh`;
- for the sidecar pair and the jammy deb, the toolchain image the leg builds
  in (GHCR, see "Toolchain images" below), and the nginx source tarball
  (sha256-pinned in the same script), and the NuGet packages the sidecar's
  test suite restores from nuget.org (versions and content hashes locked by
  the test project's lock files);
- packages from the distro mirrors inside those containers (apt and dnf), pip
  packages (pytest and pytest-timeout, pinned), npm packages (the console
  build, bazelisk) and, on Windows, Chocolatey packages (NASM, LLVM; pinned
  versions);
- the cPanel mirror list, over plain http with `gpgcheck=0`, only to read the
  module interface version the cPanel Apache provides. It feeds a check that
  warns when the repository is unreachable and fails only on a mismatch; no
  package is installed from it.

The images and mirrors are not pinned by digest, so a release build depends on
their state on the day; part of the verification is the checks inside the
packages and the smokes.

### Toolchain images

The focal leg (the sidecar pair) and the jammy leg (the jammy deb) need GCC 13
and clang 18, which Ubuntu 20.04 and 22.04 do not ship. They build in a
toolchain image instead of installing the compilers at build time: the stock
Ubuntu image, pinned by digest, with GCC 13 from the Ubuntu toolchain PPA and
clang 18 from apt.llvm.org installed once (`tools/ci/toolchain-images/`, built
and attested by `.github/workflows/toolchain-images.yml`, public on GHCR). A
build in such an image contacts neither repository.

- `install/nginx/toolchain-images.lock` names each image by digest. It is a
  file of the tree, so a release (and a candidate) builds with the images of
  its own commit, and a change of digest is a reviewed commit like any other.
  `tools/ci/toolchain_image.sh` reads it; a missing or malformed line, or a
  tag in place of a digest, stops the leg.
- The attestation of every digest in the lock is checked on every pull request
  and merge group (`CI tooling self-tests`, hosted). The build legs check it
  again before the pull where the runner's gh has the attestation command
  (the hosted runners); `TOOLCHAIN_IMAGE_VERIFY=required|auto|off` sets the
  policy (default `auto`). Jobs that only run on hosted runners set
  `required`, so a missing token or gh fails them. A job whose `runs-on`
  chooses between a hosted runner and the build-runner label sets `auto` only
  when it chose the build-runner label (whose gh lacks the attestation
  command) and `required` otherwise. The signer must be
  `toolchain-images.yml` run from `refs/heads/master`.
- The recipe checks it is in the image of its suite: every package the image's
  `/etc/pagespeed-toolchain-baked` records must be installed at exactly that
  version. Outside a toolchain image the focal and jammy recipes stop.
- `TOOLCHAIN_PPA_FALLBACK=1` (off by default, never set by the lane) builds in
  the stock image and installs the compilers from the PPA and apt.llvm.org as
  before, for a local build or an emergency when GHCR is unavailable.
- A tree from before the lock (an older tag rebuilt with the tooling from
  `master`) builds in the stock image, as it did then.

### The SBOM

The lane generates the SBOM for the stamped tree (`tools/generate-sbom.py`)
and runs the notices check and the grype and VEX gates against that file; the
generated file is the release's SBOM. It does not run `generate-sbom.py
--verify`: the committed SBOM carries the version of the tree's `VERSION`, not
the tag's, so the drift check would fail on every tag. That check belongs to
the pull request tier, once the tree's `VERSION` and the committed SBOM agree.

### The CI gates

Two gates read the CI runs of the release commit; both must pass. Both wait,
up to an hour, for a run that is still queued or in progress, retry transient
API failures, and refuse a completed run without a pass only after two
consecutive checks agree, so a flaky empty API page costs one extra poll
instead of a false refusal. A pass always needs a run that was actually seen
green. Every API failure and the deadline still refuse.

**The system-test gate** (`systest-gate`, `tools/ci/systest_gate.sh`) looks for
a completed run of `ci.yml` on `master` for the release commit in which the
jobs named `Apache System Tests` and `Nginx System Tests` (under any caller
prefix) finished with `success`. Both a `push` run and a `workflow_dispatch`
run count, and the log line names the event of the run that passed.

**The full-tier gate** (`ci-release-gate`, `tools/ci/ci_release_gate.sh`)
accepts only a `workflow_dispatch` run of `ci.yml` on `master` at the release
commit, the candidate dispatch with `full=true`. Push runs are never read, and
a scheduled nightly or a re-run of one is never evidence. In that run every
fleet job of the PR tier (the two halves of the Apache conformance table through
the job that checks them) and every job of the full tier (its event guard, path
filter and fleet-off notice aside) must be `success`, and no other job may be
`failure`, `cancelled` or `timed_out`. A dispatch without `full=true` has no
`full / ` jobs and is refused. The script's test compares its list with the
two tier workflows, so a job added to a tier without the gate list fails CI.

- `skipped` is a failure, with one allow-list: `pr / IIS System Tests` and
  `full / Windows AppVerif` need the IIS runner class and may be skipped only
  while the repository variable `FLEET_IIS_ENABLED` is not `true` when the gate
  runs. The gate then prints a `::warning::` naming the variable's value and
  each accepted job in the release evidence.
- The arm64 legs have no allow-list entry: if the hosted arm64 class is
  unavailable, the release waits or is waived explicitly.
- `full / Windows ASan` fails when the ASan runtime is missing. The gate also
  requires its step `Run the unit tests under ASan` to be `success`.
- The two `HTML cache conformance` jobs must have run their rows: with the full
  tier a hosted runner builds the optimizer lane too, and a table without
  passed rows fails.
- No job of the two tiers is `continue-on-error` today; such a job would be
  advisory (reported, not required).

### Runners

With `FLEET_ENABLED` true the build jobs run on the runner classes
(`fleet-heavy`, `fleet-windows`); otherwise the `-hosted` twins run the same
steps on GitHub-hosted runners, so the kill switch never blocks a release. The
fleet jobs use the facilities of the runner environment when set and run
without them otherwise. Release packages are built without the shared build
cache, on every runner and in a rehearsal too; a build runner keeps a disk
cache for this lane alone. A hosted twin starts empty and is a small machine
(four cores, 16 GB of memory, limited disk): it is much slower, and the builds
that are the longest on a build runner (the Apache modules and the distro
legs, which are cold builds) are not measured there yet. Their timeouts are
set to the hosted maximum for that reason. Measure with `FLEET_ENABLED` unset
before relying on a hosted release. The x64 and arm64 nginx distro legs run
as one job per distro; a job that builds more than one leg (the nginx.org
set) runs them one after the other on a small runner
(`tools/ci/release_nginx.sh` derives the concurrency from the cores and memory
it finds).

The queued-run sweep skips runs of the `Release` workflow (a real run may wait
for an approval), so a release run whose runner class is not served waits until
it is cancelled: set `FLEET_ENABLED` to anything but `true` and run it again.

Containers that run as root leave root-owned files in the workspace and the
temporary directory; the jobs that run them end with a step that re-owns those
files to the runner user, and a job that cannot clear its workspace fails
instead of continuing on stale files.

## Artifacts

Run artifacts of the lane, as kept for a few days (the file artifacts and
`release-assets` longer):

| Artifact | Content | A release file |
|---|---|---|
| `release-assets` | the validated asset set, `SHA256SUMS`, `manifest.json` | the result |
| `asset-source` | `mod_pagespeed-<version>.tar.gz` | yes |
| `asset-linux-x64`, `asset-linux-arm64` | Apache deb and rpm, `libmod_pagespeed-linux-<arch>.so` with `libmod_pagespeed-notices-linux-<arch>.tar.gz` (its `LICENSE`, `NOTICE` and `THIRD-PARTY-NOTICES`), the nginx module tarball, `pagespeed-lint-<version>-linux-<arch>.tar.gz` (`<arch>` is `x86_64` or `aarch64`) | yes |
| `asset-nginx-x64`, `asset-nginx-arm64`, `asset-nginx-el10` | nginx module debs and rpms | yes |
| `asset-apache-el10` | the stock Apache rpm built on el10 | yes |
| `asset-ea4-el9`, `asset-ea4-el8`, `asset-ea4-el10` | unsigned cPanel rpms (el10 and the others as built) | yes |
| `asset-optimizer` | the verified optimizer deb, rpm and Windows zip | yes |
| `asset-sbom` | the versioned SPDX SBOM and VEX file | yes |
| `tree` | the prepared source tree every build starts from | no |
| `stock-el8` | the stock Apache rpm built on el8 | no |
| `testdata-oldpkgs-x64` | synthetic old-version packages for the upgrade smoke | no |
| `debug-linux-x64`, `debug-linux-arm64` | unstripped module and debug symbols | no |
| `tree-sidecar` | the release tree of the sidecar pair, prepared on a hosted runner | no |
| `asset-sidecar-x64`, `asset-sidecar-arm64` | `pagespeed-sidecar-native-<version>-linux-<arch>.tar.gz`, the tested native pair of the ASP.NET Core sidecar, and `pagespeed-sidecar-native-debug-<version>-linux-<arch>.tar.gz`, its debug files | yes |
| `testdata-sidecar-results-x64`, `testdata-sidecar-results-arm64` | the sidecar's test results (trx), per framework | no |
| `unsigned-windows` | the unsigned IIS module, its symbols and the optimizer worker | no |
| `signed-windows` | the same, signed (real run) | no |
| `msi-unsigned` | the installer before signing (real run) | no |
| `msi-old` | the synthetic older installer of the upgrade gate | no |
| `asset-windows` | the Windows installer, `pagespeed-iis-<version>-win-x64.msi`, and `pagespeed-lint-<version>-win-x64.zip`: signed in a real run, unsigned in a dry run | yes |
| `release-signature` | `SHA256SUMS.asc` and `SHA256SUMS.sigstore.json` (real run) | both are added to the release by `create-release` |
| `multiple.intoto.jsonl` | the SLSA provenance of the attestation subjects (real run), uploaded by the SLSA generator | added to the release by `create-release` |
| `candidate-seal` | `candidate-seal.json`, the hashes of the sealed artifacts (candidate run only) | no |
| `adopt-binding` | `adopt-binding.json`, what an adopting run took over and the candidate's job list and `SHA256SUMS` rows (adopting run only) | no |

`validate` builds the asset set from the `asset-*` artifacts only. A directory
it does not know, an empty file, a signature file or a name outside
`[A-Za-z0-9._+-]` stops it, and so does a missing or ambiguous file of the
required set (every package kind, suite and architecture above, the Windows installer
named for the version, the sidecar pair and its debug files for both
architectures and `sidecar-pair.json`, the optimizer pair, the source tarball, the SBOM and the
VEX file; the cPanel packages of el9
and el8 on a release, none on a pre-release; a pre-release builds them as
`rehearsal-ea4-*` artifacts, outside the asset set, so the rehearsal exercises
the cPanel build and gates).

## The asset contract

This is what a consumer of the release (the process that publishes the
packages to the apt and yum repositories) relies on. `validate` produces these
files in `release-assets`; in a real run `sign-checksums` adds the signature
and `create-release` attaches all of it to the release with the same names.

### Asset names

GitHub replaces a `~` in an uploaded file name with `.`. The packages of a
pre-release and the nginx debs (`...-r1~bookworm_amd64.deb`) have a `~` in
their names, so the lane renames them before upload, and `SHA256SUMS` lists
the uploaded names. `sha256sum -c SHA256SUMS` therefore works on the downloaded
assets as they are, and the original names (which the repository tooling keys
on) are recovered from the manifest. One more rename exists: the stock Apache
rpm of el10 has no dist tag in its name and would have the same name as the
el9 one, so its asset name carries the prefix `el10-`.

### SHA256SUMS

Standard `sha256sum` output (`<hash>  <name>`), one row per file of the
release except itself, in C-locale order, with the uploaded names. It lists
`manifest.json`. A real run adds a detached, armored signature of the file,
`SHA256SUMS.asc`, made with the package signing key, so the signature covers
every file through the sums. `SHA256SUMS.asc` is the one release asset that
`SHA256SUMS` does not list.

### manifest.json

```json
{
  "schema": 1,
  "tag": "module-v1.19.0",
  "version": "1.19.0",
  "pkg_version": "1.19.0",
  "prerelease": false,
  "source_sha": "<40 hex digits: the release commit>",
  "run_id": "<workflow run id>",
  "build_run_id": "<run id of the run that built the files>",
  "build_run_attempt": "<its attempt>",
  "repository": "We-Amp/mod_pagespeed",
  "optimizer_tag": "optimizer-v1.19.0",
  "files": [
    {
      "asset": "nginx-module-pagespeed_1.19.0-r1.bookworm_amd64.deb",
      "name": "nginx-module-pagespeed_1.19.0-r1~bookworm_amd64.deb",
      "sha256": "<64 hex digits>",
      "size": 123456,
      "kind": "deb",
      "component": "module",
      "channel": "apt",
      "channel_also": [],
      "distro": "bookworm",
      "arch": "x64"
    }
  ]
}
```

| Field | Meaning |
|---|---|
| `tag`, `version` | the released tag and its version (`1.19.0-rc.1` for a candidate) |
| `pkg_version` | the version as dpkg and rpm spell it (`1.19.0~rc.1`) |
| `prerelease` | true for a release candidate; a consumer must not take one up |
| `source_sha`, `run_id`, `repository` | provenance: the commit, the workflow run that validated and signed the set, and the repository |
| `build_run_id`, `build_run_attempt` | the run and attempt that built the files: this run's own `run_id` and attempt, or the candidate run's when the run adopted them |
| `optimizer_tag` | the optimizer release the packages are paired with |
| `asset` | the uploaded name; what `SHA256SUMS` lists |
| `name` | the original name, with any `~` kept; the name to give the file when it is put in a repository tree |
| `kind` | `deb`, `rpm`, `tarball`, `so`, `zip`, `msi` or `json` |
| `component` | `module`, `optimizer`, `source`, `sbom` or `sidecar` |
| `channel` | the routing hint for repository publication: `apt`, `rpm-el9`, `rpm-el10`, `rpm-ea4`, or `none` (a direct download only) |
| `channel_also` | further channels the same file belongs to: the optimizer rpms are also in `rpm-el10` |
| `distro` | a deb suite (`noble`, `resolute`, `bookworm`, `trixie`, `jammy`), an rpm family (`el8`, `el9`, `el10`) or `any` |
| `arch` | `x64`, `arm64` or `any` |

`channel` values: debs are `apt` and the suite is in `distro` (also in the
`~suite` of the name). Rpms of el9 (the stock Apache rpm, the nginx rpms, the
optimizer rpms) are `rpm-el9`. The stock Apache rpm of el10 (dist-tagless) and
the nginx rpm of el10 are `rpm-el10` and belong in a tree of their own; the
optimizer rpms are `rpm-el9` with `rpm-el10` in `channel_also`. The cPanel
rpms of all families are `rpm-ea4`. The `.so` files, tarballs, the Windows zip,
the Windows installer, the SBOM and VEX files and the sidecar files are `none`.

A consumer should: check the tag grammar and `prerelease`; check that the
release is not a draft and that its commit is on `master`; download every
asset; run `sha256sum -c SHA256SUMS`; verify the `SHA256SUMS.asc` signature
against a pinned key; compare the set of package assets with the
manifest and refuse extra or missing files; rename each file from `asset` to
`name` as it builds its trees; and check the pair (every module package needs
the optimizer packages of `optimizer_tag` beside it).

### The sidecar native pair

The release carries the native pair of the ASP.NET Core sidecar
(`WeAmp.PageSpeed.Sidecar`), one tarball per architecture, its debug files and
its manifest:

| Asset | Content |
|---|---|
| `pagespeed-sidecar-native-<version>-linux-x64.tar.gz`, `...-linux-arm64.tar.gz` | one directory `pagespeed-sidecar-native-<version>-linux-<arch>/` with `nginx`, `ngx_pagespeed_module.so` (built against exactly that nginx), `pagespeed-nginx-launch`, `build-info.json`, `LICENSE`, `NOTICE`, `THIRD-PARTY-NOTICES` |
| `pagespeed-sidecar-native-debug-<version>-linux-x64.tar.gz`, `...-linux-arm64.tar.gz` | `nginx.debug`, `ngx_pagespeed_module.so.debug`, `pagespeed-nginx-launch.debug`, the debug files the stripped binaries name in their debug link, so a crash of a released pair can be symbolized |
| `sidecar-pair.json` | the manifest below |

`<version>` is the version of the tag (`2.6.0-rc.1` for a candidate). Every
sidecar file comes from hosted runners only: `vendor-sidecar` prepares its
own release tree, and `sidecar-pair` and `sidecar-pair-arm64` build on
hosted runners whether or not the build runners are enabled. The pair is
built by `tools/ci/release_sidecar.sh check` from that stamped tree, natively
per architecture, in an Ubuntu 20.04 image pinned by digest: glibc 2.31 is the
sidecar's compatibility floor (`docs/ci/pipelines.md`, "The sidecar native
pair"). Before it is packaged, the job checks the symbols and the glibc
floor, smokes the pair on Debian 11 and 12 before and after stripping, and
runs the sidecar's xunit suite under .NET 8 and .NET 10 with the live nginx
tests against the stripped pair; a failing or skipped test, fewer tests than
the suite holds, or a live test that did not run against the pair stops the
job before the upload. `build-info.json` names the versions
(`package_version`, `mod_pagespeed_version`, and `nginx_version`, read from
the focal row of the recipe), the `glibc_floor`, the `build_image`, the
compilers (`clang_version`, `gcc_version`), the `source_sha` and the sha256
of each binary.

`validate` writes `sidecar-pair.json` from the four tarballs
(`tools/ci/sidecar_pair_manifest.py`), after checking each pair tarball
against its `build-info.json`, the two against each other, and each debug
tarball for exactly the three debug files:

```json
{
  "schema": 1,
  "tag": "module-v2.5.1",
  "version": "2.5.1",
  "source_sha": "<40 hex digits>",
  "nginx_version": "<the focal row of the recipe>",
  "glibc_floor": "2.31",
  "build_image": "ghcr.io/we-amp/mod-pagespeed-toolchain-focal@sha256:<64 hex digits>",
  "rids": {
    "linux-x64": {
      "asset": "pagespeed-sidecar-native-2.5.1-linux-x64.tar.gz",
      "sha256": "<64 hex digits>",
      "size": 123456,
      "files": {"nginx": "<sha256>", "ngx_pagespeed_module.so": "<sha256>", "...": "..."},
      "clang_version": "<clang --version>",
      "gcc_version": "<gcc-13 --version>",
      "debug": {"asset": "pagespeed-sidecar-native-debug-2.5.1-linux-x64.tar.gz", "sha256": "<64 hex digits>", "size": 123456}
    },
    "linux-arm64": {}
  }
}
```

All five files are listed in `SHA256SUMS`, so the release signature covers
them. `validate` and `create-release` run the tooling of `master` (as they do
for `release_manifest.py`), so the `sidecar_pair_manifest.py` that writes and
checks the manifest is the one on `master` when the tag is released, which
may be newer than the tag's; a consumer verifies with the script of the
tagged tree (below).

**The pin contract of a consumer** (the NuGet lane of the optimizer
repository, which packs the pair into
`WeAmp.PageSpeed.Sidecar.NativeAssets.Linux`). The consumer:

- pins one module release by its exact tag, never "latest" and never a tag
  pattern, together with the sha256 of that release's `SHA256SUMS` and of its
  `sidecar-pair.json`, in a file committed to its own repository;
- refuses a draft or a pre-release, downloads `SHA256SUMS`,
  `SHA256SUMS.asc`, `sidecar-pair.json` and the tarballs it packs, checks the
  two pinned hashes, and verifies `SHA256SUMS.asc` with gpg against the
  release signing key whose fingerprint it has committed (the package
  signing key above, published with the repository's security policy),
  refusing any other signer;
- checks every downloaded file with `sha256sum -c` against the rows of
  `SHA256SUMS` for exactly those files: every row it needs must be present,
  and no `--ignore-missing`;
- runs `sidecar_pair_manifest.py verify --tag <tag> --version <version>
  --source-sha <source_sha>` taken from the tagged tree at `source_sha` (the
  `mod_pagespeed-<version>.tar.gz` source tarball of the same release, or a
  checkout of that commit), not from a later branch;
- packs only the binaries and `build-info.json` of each pair tarball into
  `runtimes/<rid>/native/`.

## Reading a failed run

- `validate` names every missing or ambiguous file of the set. A new package
  kind needs a line in `tools/ci/release_manifest.py` (the artifact table and
  the required set) in the same change that adds the job.
- `validate` also checks the version of every package against the tag and
  that the Apache packages require the optimizer at exactly the pair version.
- A job that fails on a runner class is re-run alone with "Re-run failed
  jobs"; the `tree` artifact is kept for three days. After that, run the
  whole workflow again.
- The cPanel jobs fail, on a release and on a pre-release alike, when the stock
  rpm's name does not match the spec (a pre-release's is `X.Y.Z~pre.N`): `%global mps_version` in `packaging/cpanel` must be bumped with the
  module version. The weekly rehearsal is the exception: its version comes
  from the optimizer pin and differs from the spec after a module-only
  release, so the lane passes `--rehearsal` (from the version job's
  `rehearsal` output) and the spec is built at the rehearsal version, with a
  notice.

## The nginx.org rebuild lane

`nginx-org-rebuild.yml` builds `nginx-module-pagespeed-nginxorg`, the module
for nginx.org's stable nginx (the nginx of the official nginx Docker image),
for the cells of the `nginxorg` set in `tools/ci/release_nginx.sh` (Debian 13
and Ubuntu 24.04 as debs, Enterprise Linux 9 as an rpm, x86_64). That nginx
moves on its own schedule, and a dynamic module loads only into the exact
nginx it was built against, so the lane rebuilds the current module release
for each new nginx.org stable patch without a module release.

**Dispatch.** By a person, on `master`, naming the current module release:

```
gh workflow run nginx-org-rebuild.yml --ref master -f module_tag=module-vX.Y.Z \
  -f nginx_version=A.B.C -f nginx_sha256=<sha256 of nginx-A.B.C.tar.gz> -f dry_run=true
```

The event guard refuses another event, an app or bot actor, any ref but
`refs/heads/master` (a tag included) and a `module_tag` outside
`module-vX.Y.Z`; the input reaches the scripts through the environment only.

`lane_revision` (default 0) rebuilds the same module and nginx pair;
`previous_nginx_version` and `previous_nginx_sha256` are needed only for a
cell's first ship (below). `dry_run` defaults to true: build, test and
validate, sign and release nothing.

**What it checks before it builds** (`plan`): the input grammar; that
`module_tag` is the module release `/releases/latest` names, published and
not a pre-release; that no tag or release exists yet for this pair and revision;
the release's `SHA256SUMS` signature against `RELEASE-SIGNING-KEY.asc`, the
manifest and source tarball rows, and that the commit of `module_tag` is the
manifest's `source_sha`; the nginx tarball against the given sha256, and its
signature against nginx.org's signing keys pinned in
`tools/ci/nginx-org-source-signers.asc`; and, per cell, the newest published
package, read from the repository's signed `InRelease` and `Packages` index
(for Enterprise Linux 9: the yum tree's `repomd.xml`, its detached signature
by the repository key, and the `primary` index it lists).
An nginx on another stable line than the published package, or older than
it, is refused: a new stable line is a change of the leg table, not a
dispatch.

**Build and tests.** The packages are built from the release's own source
tarball (its commit stamp must be the release commit) with the build scripts
of that tree, driven by `tools/ci/release_nginx.sh` from the run's commit, so
the leg table, the gates and the tests can change without a module release. Then
the exact-set check, the version and nginx pin of every package, the
symbol-leak gate and the load check (nginx.org's nginx on each cell, and the
`nginx:<version>` image for Debian 13). The upgrade tests
(`test/package-test/check-nginx-org-upgrade.sh`) start from each cell's
published package; a cell with none is on its first ship, and the lane then
builds the previous nginx.org patch from the same tree to start from. With the
same nginx on both sides (after a module release, or for a lane revision) the
scenarios that need a newer nginx do not run.

**Versions.** The package version names the module release, the nginx and a
lane revision: `X.Y.Z-r0+ngxA.B.C~trixie`, then `X.Y.Z-r0+ngxA.B.C.1~trixie`
for revision 1, which sorts above the first build of the pair and below
`X.Y.Z-r0+ngxA.B.D~trixie`. The rpm carries the same in its release:
`X.Y.Z-0.ngxA.B.C.el9`, then `X.Y.Z-0.ngxA.B.C.1.el9`. A new module release
sorts above every build of the previous one, so a module release is followed
by a lane run at the current nginx.

**A real run** (`dry_run` false) signs `SHA256SUMS` and creates the release
`nginxorg-vX.Y.Z-ngxA.B.C` (`-rN` for a revision) at the module release's
commit, in the jobs of the `release` environment, as the module lane does. The
release is made with the workflow token, so creating its tag starts no other
workflow, and is never marked latest; `release.yml` passes only `module-v*`
tags to the module lane. The asset set is checked by `release_manifest.py`
with the profile `nginxorg`: one package per cell, nothing else, and the
manifest also carries `nginx_version` and `nginx_sha256`. A real run also
records the SLSA provenance of every file and `SHA256SUMS`
(`multiple.intoto.jsonl`, the `provenance` job after `sign-checksums`, the
same generator call as the module lane's), which `create-release` checks
against the set with `tools/ci/check_slsa_provenance.py --exact` (the
subjects are exactly the files and `SHA256SUMS`) and adds to the release; a
dry run of this lane does not record it.

Every job runs on a GitHub-hosted runner.

**Where each part comes from.** The workflow file runs from `master`, at the
commit the dispatch was made at (`github.sha`), so a fix to the lane takes
effect for the current module release without a new one. Every checkout in
the workflow names that commit, never the moving `master` ref, so the plan,
the approval and the signing jobs run the one reviewed tree; the plan's
summary, and the names of the `release` jobs, show the workflow commit,
`module_tag` and `source_sha` the approval is for. From that commit come the
tooling (`tools/ci`), the tests (`test/package-test`), the key files and the
key fingerprints (`tools/ci/nginx_org_lane.sh pins`), so a new nginx.org
signing key or a gate change needs no release. The module release itself
comes from `module_tag` and nothing else: its signed `SHA256SUMS`, its
manifest and its source tarball. Everything the build runs inside a leg's
container (`install/nginx/build_module_in_container.sh`,
`install/nginx/build_nginx_deb.sh`, `install/nginx/build_nginx_rpm.sh`, the
Bazel files, the patches, `net/instaweb/public/VERSION`) is the tarball's,
extracted into a directory of its own; the driver copies only
`release_nginx.sh` and its three helpers from the run's commit, and the
gates and tests from that commit only read the built packages. The driver's
own part of each leg is the run's commit's too: the inline container script
(including the LASTCHANGE pin of the package revision), the choice of each
leg's image and the environment the leg runs with. A tree that cannot build the lane's
version shape fails the version check before anything is published.

The SLSA provenance of a lane release names `refs/heads/master`, the ref the
run was at; the manifest's `source_sha` binds the files to the module
release (SECURITY.md has the verify command). A real run of this lane needs
the `release` environment's deployment policy to admit `refs/heads/master`
besides the `module-v*` tags. A dry run never reaches the environment:
`sign-checksums` and `create-release` are skipped by their `if:` before the
environment is evaluated, and the provenance call runs only after
`sign-checksums`. "Re-run failed jobs" does not re-run an `event-guard` that
passed, so the actor of a re-run is not checked again there; the required
reviewers of the `release` environment are the check on that path.
`create-release` checks again, before it creates anything, that
`module_tag` (an annotated tag dereferenced) still names `source_sha`.

## Tooling

| File | Purpose |
|---|---|
| `tools/ci/release_version.sh` | tag grammar, derived versions, VERSION stamping (`--self-test`) |
| `tools/ci/release_manifest.py` | asset set, `SHA256SUMS`, `manifest.json`, verification (`--self-test`) |
| `tools/ci/release_nginx.sh` | the nginx distro legs and their gates (`--self-test`) |
| `tools/ci/nginx_org_lane.sh` | the checks of the nginx.org rebuild lane: inputs, pinned-key signatures, the release set, the signed package index, the previous package, the stable line (`--self-test`) |
| `tools/ci/nginx-org-source-signers.asc` | the nginx.org signing keys the lane checks nginx source releases against |
| `tools/ci/release_sidecar.sh` | the sidecar native pair: build, gates, smoke, strip, tests, the release tarballs (`--self-test`) |
| `tools/ci/sidecar_pair_manifest.py` | `sidecar-pair.json`, and its verification against the tarballs (`--self-test`) |
| `tools/ci/release_ea4_build.sh` | the cPanel package from the stock rpm; refuses a spec whose `mps_version` is not the release version (`--self-test`) |
| `tools/ci/check_module_optimizer_version.py` | from 2.5.0 on, the module version must equal the pinned optimizer's `VERSION.txt` at `optimizer_commit`; below 2.5.0 it passes with a notice; `--dry-run` (passed while the pin is not the paired tag) turns a mismatch into a warning and skips `-pre` tags (`--self-test`) |
| `tools/ci/test_cache_gen_for_version.sh` | the version -> optimizer cache generation table of the two upgrade rehearsals (v3 from 2.5.0 on, v4 from 2.14.0 on) |
| `tools/ci/upgrade_rehearsal_version.py` | the module version the upgrade rehearsal of the PR tier installs (`tools/ci/test_upgrade_rehearsal_version.sh`) |
| `tools/ci/check_slsa_provenance.py` | the SLSA provenance against the set before `create-release` attaches it: a Sigstore bundle or DSSE envelope of an SLSA provenance statement, every subject a file of the set with its digest, `--exact` for a statement that covers the whole set (`--self-test`, against the real v2.1.0 bundle in `tools/ci/testdata/slsa-provenance/`) |
| `tools/ci/release_signature_check.py` | structural check that Windows files and the installer carry a signature (`--self-test`) |
| `tools/ci/Sign-Windows.ps1` | Authenticode signing with Trusted Signing and verification (status Valid and signer subject exactly `CN=We-Amp B.V., O=We-Amp B.V., L=Castricum, C=NL`), used by the two signing jobs |
| `tools/ci/ref_guard.sh`, `tools/ci/test_ref_guard.sh` | the ref guard (candidate mode included) and its test |
| `tools/ci/release_adopt.py` | the candidate seal (`seal`), the adoption checks (`verify`, `upload-check`, `binding-hash`, `check-files`, `check-needs`, `check-sums`), the adoption job schema (`schema --print`) (`--self-test`) |
| `tools/ci/rehearsal_fulltier_gate.sh`, `tools/ci/test_rehearsal_fulltier_gate.sh` | the 7-day full-tier gate of the weekly rehearsal and its test (`--self-test`) |
| `tools/ci/release_job_graph.py` | the job graph of a pipeline file per event, and the comparison of two files (`--self-test`) |
| `tools/ci/systest_gate.sh`, `tools/ci/test_systest_gate.sh` | the system-test gate and its test |
| `tools/ci/ci_release_gate.sh`, `tools/ci/test_ci_release_gate.sh` | the full-tier gate and its test |

The self-tests run in the `CI tooling self-tests` job of `ci.yml`.
