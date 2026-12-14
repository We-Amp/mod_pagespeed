<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright (c) 2024-2026 We-Amp B.V. -->

# Vendored C/C++ CVE matcher

This directory holds the CVE scanner for mod_pagespeed 1.1's **vendored
C/C++ Bazel dependencies** — the ~27 `http_archive` / `git_repository` deps
declared in [`bazel/repositories.bzl`](../../bazel/repositories.bzl).

It is the C/C++ half of our dependency verification.
The npm / Docker-image / lockfile half is handled by the SBOM + grype + OpenVEX
gate (`tools/generate-sbom.py`, `tools/ci/validate-vex.py`, `sbom/`). grype on
its own cannot match source-built C/C++ Bazel deps (see below), so this matcher
is the primary C/C++ scan. The SBOM also carries each C/C++ dep's CPE (see
[Scanner identities](#scanner-identities)), so grype's SBOM gate matches those
deps too, as a second opinion without the release-date filter.

## Why grype/syft can't do this for vendored C/C++

A Bazel `http_archive` is a tarball pinned by SHA. There is no package manager,
no `Package-URL` ecosystem coordinate, and no CPE recorded anywhere in the build
graph. `syft dir:` finds **zero** C/C++ packages from source, and grype has
nothing to match a CVE against. Injecting *synthetic* CPEs into the SBOM and
letting grype match them is noisy and — critically — has **no per-dependency
release-date filter**, so it floods you with CVEs that were already fixed in the
version you pinned.

## The model (Envoy's `tools/dependency/`)

We adopt Envoy's approach (it is a large C++/Bazel project we already vendor):

1. **Annotate** every vendored dep with a **CPE** and a **release_date**
   ([`cpe-map.yaml`](cpe-map.yaml)). The CPE is the CVE-matchable identifier
   (`cpe:2.3:a:vendor:product`); deps with no applicable CPE are set to `N/A`
   **with a mandatory justification**. Versions are *not* duplicated here — they
   live as `*_VERSION` / `*_COMMIT` constants in `repositories.bzl` and are
   resolved at scan time, so version drift is structurally impossible.

2. **Match** ([`cve_scan.py`](cve_scan.py)): for each CPE, query the NVD 2.0 CVE
   feed by `virtualMatchString` (CPE with a wildcard version), then keep only
   CVEs **published after that dep's `release_date`** and **at/above a severity
   threshold** (default: CVSS ≥ 4.0, i.e. medium+), minus the ignore-list. The
   release-date filter is what makes the output actionable — it drops the CVEs
   that the pinned version already contains the fix for (e.g. 47 of 54 high+ curl
   CVEs are pre-8.20.0 and filtered out). A CVE published after the release
   date is then checked against NVD's own affected configurations for the
   dep's CPE (versionStart/End bounds, compared as dotted numerics): one
   whose version ranges exclude the pin is listed, with the excluding
   bounds, in an "outside NVD's affected range" section instead of as a
   finding. Only a range can exclude the pin. The CVE stays a finding, with
   a note, when NVD lists only exact versions (often just the version the
   bug was reported against), when the pin or a bound cannot be compared (a
   commit pin, a date-shaped bound), when the CPE is in a negated node, and
   when the dep's upstream feed lists the pin as affected or cannot be
   ordered against it. A CVE with no configuration for the CPE (not yet
   analysed by NVD) is decided by the release date alone. A range whose
   bounds are all dates (NVD's form for a project without release numbers,
   such as some older libaom records) is compared with the dep's
   `release_date`, even for a commit pin.

   A library NVD files under more than one vendor name lists the further
   names in `cpe_aliases`. Each name is queried and kept in the snapshot, a
   record filed under several names counts once, its range is read under
   every name it was found under (it is outside NVD's range only when every
   name's range excludes the pin), and the SBOM carries a versioned `cpe23Type`
   reference for every name.

   "Fails closed" covers versions the check cannot compare. It does not
   cover NVD data that is wrong or incomplete: a range NVD drew too narrow
   still excludes the pin unless the upstream feed or the OSV-by-commit
   source says otherwise. grype reads the same NVD ranges, so the two
   scanners share that blind spot; the upstream feeds and OSV are the
   defence in depth. The weekly refresh lists every CVE newly classified
   outside the range in its pull request, for a reviewer to check.

3. **Retire fixed-in-pin findings from the upstream feed** (`osv_feed` in
   `cpe-map.yaml`): see [Upstream OSV feeds](#upstream-osv-feeds-fixed-in-pin)
   below.

4. **Add OSV records for the pinned commit** (`osv_git` in `cpe-map.yaml`):
   see [OSV by commit](#osv-by-commit) below. This is the only source for a
   dep with `cpe: "N/A"`, and it catches CVEs NVD has not analysed yet.

5. **Suppress** ([`cve-ignore.yaml`](cve-ignore.yaml)): a VEX-with-justification
   ignore-list. Every entry **requires** a `justification` — the scanner rejects
   entries without one. This is the durable record of every "not affected"
   decision for the C++ surface (the analog of `sbom/*.vex.json` for grype). An
   entry may carry `fixed_in: "<version>"`: it then applies only while the
   pinned version is `>= fixed_in`. OSV records without a CVE id are suppressed
   in [`osv-ignore.yaml`](osv-ignore.yaml), where every entry holds for one
   exact `pinned_version` only.

6. **Gate on completeness** ([`validate-deps.py`](validate-deps.py)): fails if any
   dep in `repositories.bzl` lacks a `cpe` + `release_date` (or an explicit
   `cpe: "N/A"` + justification), or that names no OSV source (`osv_git`, or
   `osv_none` with a reason; an `N/A` dep must have `osv_git`). A new C++ dep
   therefore **cannot land unscanned**. This is the anti-drift guard, and it runs offline on every
   PR/push. It also fails on a `fixed_in` ignore entry that is above the pin
   (inconsistent), and on **any** ignore entry that no longer suppresses a
   finding in the committed snapshot (stale), the same rule as a stale
   `cpe-map.yaml` entry. A dead suppression would otherwise silently hide the
   CVE again if NVD ever re-lists it. Prune it; the justification stays in git
   history for re-triage.

6. **Gate on scanner identity** (also `validate-deps.py`): every dep must have
   an identifier a vulnerability scanner can match, or an explicit, reasoned
   `scan_exempt` in `cpe-map.yaml`. See [Scanner identities](#scanner-identities).

The dep enumeration and version resolution are **reused from
`tools/generate-sbom.py`** (its `cpp_dep_pins()`, built on the `CPP_DEPS` list
and `parse_bzl_constants()`), so the SBOM and this matcher can never disagree
about which deps exist or what version is pinned. `cve_scan.py` reads only
`cpp_dep_pins()` and `CVE_SCAN_PRODUCT` (the product name in its report) from
that file, so other repositories can carry the same `cve_scan.py` byte for
byte and provide the two names from their own generator.

## Upstream OSV feeds (fixed in pin)

Upstream projects often publish their advisories on release day and NVD days
later. A CVE fixed *by* the pinned release is then published after its
`release_date`, so the date filter keeps it, and every bump used to need one
hand-written "fixed in the pinned version" suppression per CVE (35 of them for
curl 8.20.0 through 8.22.0).

For a dep whose upstream publishes its own OSV feed, `cpe-map.yaml` records it
(`osv_feed: "https://curl.se/docs/vuln.json"` for curl). The scanner reads the
feed's SEMVER ranges for the CVE (matched through `aliases`) and drops the
finding when the pinned version is **not affected and a `fixed` event is at or
below it**, using the OSV range evaluation rules and dotted-numeric version
comparison. Checking only "some `fixed` <= pin" would be wrong: curl backports
fixes (for example fixed 8.20.1 on the 8.20 branch while 8.21.0 stays
affected). Dropped CVEs are printed in a separate **"Fixed in pin per upstream
feed"** section and listed under `fixed_in_pin` in the JSON report; they are not
hidden.

The feed is captured into `nvd-snapshot.json` (`osv_feeds`, keyed by URL,
pruned to each record's id, CVE aliases and SEMVER events) by the same daily
refresh, so the per-PR scan stays offline and reproducible. If the daily fetch
of a feed fails, the previous snapshot copy is kept. If the feed is missing from
the snapshot or malformed, the scanner prints a warning for that dep and falls
back to NVD findings plus the ignore list, so the blocking gate reports those
findings rather than passing quietly.

Use only a feed the upstream project itself publishes. For a dep without one,
the `fixed_in` field on an ignore entry is the lighter tool: it stops applying
if the pin ever drops below the fix, and `validate-deps.py` flags it once it
suppresses nothing (as it does for every entry).

## OSV by commit

NVD's CPE search misses two things: deps with no CPE at all (re2, zlib-ng,
ada, libpsl, ed25519, the googleurl copy, Cyclone), and CVEs NVD has not
analysed yet, which carry no CPE configuration and so match nothing. OSV.dev's
GIT ecosystem records affected commit ranges, so a query for the pinned
commit returns the records whose range contains it, and none that the pin
already fixes.

**This coverage is best-effort.** OSV lists a commit only where some record
carries git ranges for that repository. Queried at old tags with known CVEs,
libwebp, nginx, aom, giflib and protobuf returned no records at all, and none
of the seven no-CPE deps has a positive control (a known-affected commit
that OSV reports). An empty OSV result is not evidence that a pin is clean;
libevent is the dep where OSV is known to work (its 2.1.12 pin returns the
eight CVEs fixed in 2.1.13).

`cpe-map.yaml` names the repository (`osv_git`) and, unless the pin is a full
commit, the tag template (`osv_ref`, e.g. `release-{version}` for libevent,
`curl-{version_us}` for curl). The refresh resolves the tag with
`git ls-remote` (peeling annotated tags) and queries `api.osv.dev/v1/query`
by commit; a full-commit pin is first checked to exist in that repository,
so a wrong `osv_git` fails the refresh instead of reading as "no records".
`osv_git` must name the same repository as `generate-sbom.py`'s `repo` where
that is set. A dep with no usable git repository says why in `osv_none`
(optipng: SourceForge tarballs only); it is matched through NVD alone.

Each OSV record then goes through, in order:

1. **Dedupe:** if the NVD path reported or retired its id or a CVE alias for
   the dep (a finding, fixed in pin, or an applied `cve-ignore.yaml` entry),
   the NVD path decides. A CVE NVD lists but drops (rejected, unscored, below
   the floor, published before the release date) is still evaluated here.
2. **Severity:** the record's CVSS v3 vector gives the score; without one,
   its severity label (OSS-Fuzz and GitHub advisories carry one); without
   either (a CVSS v4-only or unscored record) it is gated as **HIGH**. The
   report names every record gated through that fallback.
3. **Retirements:** the upstream feed and `cve-ignore.yaml` by CVE alias, and
   `osv-ignore.yaml` by id or alias at the exact `pinned_version`. A
   `cve-ignore.yaml` entry with `fixed_in` that retires an OSV record (which
   says the pinned commit is affected) gets a note in the report.

There is no release-date filter: the commit range is already version-precise.

The snapshot stores the result keyed by commit (`osv_pins`: dep → pin, tag,
repository, commit; `osv_commits`: commit → pruned records with id, aliases,
published, summary, CVSS v3 vector and severity label), refreshed with the NVD
data under the same `generated` stamp and age rules. The per-PR scan is
offline and **fails closed**: a dep whose current pin (or `osv_git`/`osv_ref`)
does not match its snapshot entry, i.e. a bump without a snapshot rebuild,
is an evaluation error and fails `--fail-on`.

## The reproducible NVD snapshot (per-PR offline matching)

Hitting NVD live is slow and non-reproducible: unauthenticated callers are
rate-limited to ~5 requests / 30s, and the same CPE returns different CVE sets
day to day. That is fine for a daily cron, but it cannot run **per-PR** (too
slow) and it cannot be **reproducible** (a re-run drifts). So we keep a
committed, compact **NVD snapshot** that the per-PR job scans **offline in
seconds**:

> **[`nvd-snapshot.json`](nvd-snapshot.json)** — the only fields the matcher
> reads, per CPE: each CVE's `id`, `published`, `vulnStatus` (only when
> `Rejected`), the English description, and the single highest-priority CVSS
> base score + severity. Since schema 2 it also carries `osv_feeds`: each
> upstream OSV feed named in `cpe-map.yaml`, pruned to record id, CVE aliases
> and SEMVER range events (a schema-1 file still loads, without feeds). Since
> schema 3 it carries the [OSV by commit](#osv-by-commit) records
> (`osv_pins`, `osv_commits`). Each CVE also keeps `nvd_affected`: its
> vulnerable NVD configuration entries for the CPE it was fetched for, as an
> exact version string or a dict of version bounds; a snapshot built before
> that has none, and the matcher then uses the release date alone. ~300 KB for the 19 CPE'd deps / ~380 CVEs. Deterministic
> (sorted CPE keys, CVEs sorted by id, `sort_keys`, trailing newline) so the
> daily refresh produces a clean diff and a re-run reproduces byte-for-byte.

**Why a committed snapshot (vs `actions/cache` or GCS)?**

- **Reproducible by construction.** The data the PR scans is a git-tracked file.
  A PR scanned today and re-run tomorrow gives the *same* result unless the
  committed snapshot changed — and when it changes, the change is a reviewable
  diff. `actions/cache` keyed by date is restorable but its content is neither
  diffable nor durable (7-day LRU eviction breaks reproducibility for older PRs).
- **No extra auth / no network on the PR path.** GCS (Envoy-style) would need a
  service-account key that lives on one machine only, *not* on the CI runner
  that runs this workflow — so GCS was rejected. The snapshot needs
  nothing but `git checkout`.
- **Fast.** Local file read → the whole 19-CPE scan runs in ~0.05 s.

### How it refreshes

The weekly `nvd-snapshot-refresh.yml` workflow (Monday 06:23 UTC + manual
dispatch) hits NVD live with `--refresh`, rebuilds the snapshot with
`--build-snapshot`, and proposes it to `master` from `bot/nvd-snapshot-refresh`
(force-pushed by each run, one commit on top of master). It opens the pull
request, or updates the open one; when the workflow token may not open pull
requests it files one issue with the link that opens it. The workflow token
does not start the pull request checks: close and reopen the pull request to
run them. The committed snapshot is as fresh as the last merged refresh.

The nightly `nvd-scan` job also rebuilds the snapshot, as a report and an
artifact only. A night where NVD is unreachable is skipped with a warning, but
fails once the committed snapshot is past the warning age.

**Snapshot age.** `cve_scan.py --snapshot` reads the snapshot's `generated`
stamp: older than `SNAPSHOT_WARN_AGE_DAYS` (14) it warns, older than
`SNAPSHOT_MAX_AGE_DAYS` (30), or with no readable stamp, it exits 2 without
scanning. An old mirror misses every CVE published after it was built, so it
must not pass the gate silently.

**Hand edits.** A pull request that changes the snapshot gets the same
no-loss check in the PR pipeline (`check_snapshot_refresh.py --pr`, which
skips only the age limit on the stamp, and rejects a stamp earlier than the
base snapshot's, so an older list entry cannot be reused by backdating the
stamp): a dropped CPE, CVE id, feed entry or
OSV pin record fails it, with the ids listed. A removal NVD made passes only
when both hold:

- every dropped item is listed in
  [`nvd-snapshot-removals.json`](nvd-snapshot-removals.json) with the date
  of the new snapshot's `generated` stamp and the reason (the CPE and the
  CVE id; `feed <url>` and the entry id; `OSV <dep>` and the record id; id
  `*` for a whole CPE, feed or pin). An entry for another snapshot date does
  not count, so each removal is reviewed once, for the snapshot that makes
  it, and the list keeps the record. `validate-deps.py` checks the file's
  shape on every run;
- the pull request carries the label `nvd-snapshot-removal-reviewed`, added
  by the reviewer after checking the entries (re-run the job after
  labelling).

Neither waives a drop that is not listed, or a malformed, stale-schema or
oversized file. Whether a problem is a drop is decided where the check
finds it, never from the message text. The check compares ids: a kept record whose range, date or
score is edited by hand is not detected, by this check or by the refresh.

**Size.** The refresh proposes nothing when the rebuilt file is over 1.5 MB:
a larger snapshot goes to a release asset, or is compressed and filtered
further, instead of into git.

**Stale suppressions on a refresh.** New NVD data can make a `cve-ignore.yaml`
entry stale (NVD re-maps, rejects or rescores the CVE). The refresh job runs
`validate-deps.py` against the rebuilt snapshot and lists such entries in the
PR body, and that PR's completeness gate fails. Prune the entry with a commit
on `bot/nvd-snapshot-refresh` and merge the same day, before the next run
force-pushes the branch. A pruning PR against master alone cannot pass: master's
older snapshot still lists the CVE, so its per-PR scan would report it.

### How the PR job uses it

The `pr-snapshot-scan` job runs on every PR/push touching the C++ dep surface:

```sh
tools/dependency/cve_scan.py --snapshot tools/dependency/nvd-snapshot.json
```

This is **offline, fast, reproducible, and report-only** today. The matching
logic is identical to a live run — the snapshot feeds the same
`scan()`/`cve_severity()`/`cve_published()` code path, so the per-PR findings
equal what a (slow) live scan would have produced from the same snapshot date.

## Files

| File | Role | When it runs |
|---|---|---|
| `cpe-map.yaml` | curated `name → {cpe, release_date, justification?}` | committed; reviewed like code |
| `cve_scan.py` | NVD matcher (fetch + cache + snapshot + date-filter + report) | per-PR (snapshot), nightly (live report), weekly (snapshot refresh PR) |
| `nvd-snapshot.json` | committed compact NVD mirror (per-CPE minimal CVE records) | **committed**; refreshed weekly by a reviewed PR, scanned per-PR |
| `cve-ignore.yaml` | VEX-style suppression list (justification mandatory, optional `fixed_in`) | read by `cve_scan.py` |
| `osv-ignore.yaml` | suppression list for OSV records (justification and exact `pinned_version` mandatory) | read by `cve_scan.py` |
| `validate-deps.py` | completeness / anti-drift gate (CPE and OSV source), `fixed_in` and `pinned_version` consistency, staleness of every ignore entry | **every PR/push** (fast, offline) |
| `envoy_filter_deps.py` | report-only OSV.dev scan of the external repositories the Envoy filter links (input: a `bazel cquery` label list) | nightly, Envoy filter job (job summary; never fails) |
| `../../test/tools/dependency/envoy_filter_deps_test.py` | unit tests for the Envoy filter report (offline, stubbed network) | **every PR/push** touching this surface |
| `../../test/tools/dependency/cve_scan_test.py` | unit tests (version order, OSV rule, fallback, `fixed_in`, stale entries) | **every PR/push** touching this surface |
| `.cve-cache/` | cached raw NVD responses + JSON report | gitignored, never committed |

## Usage

```sh
# Completeness gate (fast, offline) — fails if a dep is un-annotated.
tools/dependency/validate-deps.py

# Per-PR scan against the committed snapshot (offline, ~0.05 s, reproducible).
tools/dependency/cve_scan.py --snapshot tools/dependency/nvd-snapshot.json
tools/dependency/cve_scan.py --snapshot ... --fail-on high   # blocking variant

# Live CVE scan against NVD (caches raw responses under .cve-cache/).
tools/dependency/cve_scan.py                       # all deps, medium+
tools/dependency/cve_scan.py --severity high       # high+ only
tools/dependency/cve_scan.py --dep curl --dep envoy # subset
tools/dependency/cve_scan.py --offline             # .cve-cache only, no network
tools/dependency/cve_scan.py --refresh             # ignore cache, re-fetch

# Daily-cron refresh: live scan + rebuild the committed snapshot.
tools/dependency/cve_scan.py --refresh \
    --build-snapshot tools/dependency/nvd-snapshot.json
```

NVD rate-limits unauthenticated callers (~5 requests / 30s); the live scanner
caches per-CPE and sleeps ~7s between requests. Set `NVD_API_KEY` to raise the
limit. The scanner is **report-only by default** (exits 0); pass `--fail-on
<severity>` to make findings fatal. The completeness gate is always blocking.

## Report-only → ratchet (the flip-to-blocking step)

Both NVD-touching paths land **report-only** first, so a flood of untriaged
findings on a brand-new scanning surface cannot block every PR on day one: the
matcher prints a per-dep findings table and writes a JSON report, but never
fails CI by default.

The per-PR `pr-snapshot-scan` job is structured so flipping it to **blocking is a
one-line change**: in
the scheduled C/C++ CVE-scan lane,
set the `FAIL_ON` env var on that job (empty = report-only; `high` /
`critical` / `medium` = fail the PR on a finding at/above that severity). The job
already forwards a non-empty `FAIL_ON` to `cve_scan.py --fail-on`.

The intended ratchet: first triage the existing snapshot findings — bump the dep
where upstream has a fix, or record a justified suppression in `cve-ignore.yaml`
(or a `sbom/*.vex.json`) where not applicable — until the snapshot scan is clean
at the target severity, *then* set `FAIL_ON: high` so any **new** high+ CVE that
lands (via a daily snapshot refresh) blocks the next PR that touches the dep
surface. Because the snapshot is reproducible, a PR can never flap between pass
and fail without a reviewable snapshot/dep/ignore-list change.

## Scanner identities

A component nobody can match is invisible to every scan: before brotli was
listed, a brotli decoder CVE (CVE-2026-111497) matched nothing here. Every
`CPP_DEPS` entry therefore carries at least one identity a scanner can use,
and `validate-deps.py` fails when one has none:

| Identity | Where | Who matches it |
|---|---|---|
| NVD CPE | `cpe-map.yaml` `cpe`; emitted in the SBOM as a versioned `SECURITY`/`cpe23Type` reference | this matcher (NVD), grype (SBOM gate) |
| GitHub source repository | `generate-sbom.py` `repo`; emitted as a `pkg:github` purl | OSV's GIT ecosystem (repository URL + commit or tag) |
| `scan_exempt: "<reason>"` | `cpe-map.yaml` | nobody: the reason says why none applies |

What does not count: a `pkg:github` or `pkg:generic` purl as such. Checked on
2026-12-13, neither OSV's purl query nor grype matches either form for a C/C++
library (both returned nothing for brotli 1.1.0, which OSV lists as affected
by commit and by repository + tag). The repository is the usable part.
A component identified only by its repository is scanned through
[OSV by commit](#osv-by-commit): `cpe-map.yaml` `osv_git` names the repository
the scan resolves the pin in, and `validate-deps.py` requires it for every
`cpe: "N/A"` dep.

The CPE version in the SBOM is the upstream **release** the pin corresponds
to, because grype compares that version, not `versionInfo`, against NVD's
ranges. It comes from the resolved version or the purl tag when either is a
plain release number (`curl-8_24_0` -> `8.24.0`), else from an explicit
`cpe_version` in `CPP_DEPS` (apr's 1.7.x branch commit -> `1.7.6`); the
generator fails when a CPE dep has neither. A wrong `cpe_version` hides or
invents grype findings, so verify it against the upstream tags. grype has no
release-date filter: its date-bounded and fixed-before-release matches are
recorded in `sbom/pagespeed-1.1.vex.json`, kept in step with
`cve-ignore.yaml`.

## Honest limitations

- **Sub-deps a vendored library bundles internally are invisible.** We annotate
  what we *declare* in `repositories.bzl` and `MODULE.bazel`, plus brotli from
  Envoy's module graph. If, say, Envoy or protobuf statically
  bundles a third library that we never declare, that library's CVEs are not
  matched here. Backstops: the runtime Docker image / built `.deb`+`.rpm`
  scan (catches dynamically-linked `.so`s via grype's reliable OS-package path),
  syft's binary classifier (some statically-linked libs in the ELF), and the
  hand-maintained CVE comments in `repositories.bzl`.
- **Envoy's own module graph is not listed and not scanned.** MODULE.bazel.lock
  resolves 178 modules. Apart from the handful the SBOM lists, about 170 of
  them come in only through Envoy (Envoy's own dependencies, rule sets and
  build tools; some, such as Envoy's copies of curl and libevent, are separate
  copies at other versions from the ones the SBOM lists). None of them is in
  the SBOM, `cpe-map.yaml` or this scan. They are source-only: they serve the
  source-only Envoy filter, and no binary artefact contains them. The
  nightly Envoy filter job reports, without gating, the OSV.dev records of
  the external repositories the filter links
  ([`envoy_filter_deps.py`](envoy_filter_deps.py): a `bazel cquery` of the
  filter's C/C++ targets in the target configuration, each registry module
  resolved through MODULE.bazel.lock and its registry `source.json` to a
  GitHub commit, then queried by commit). Repositories it cannot resolve that
  way (module extensions, overrides, sources not on GitHub) are listed as not
  scanned. Beyond that report, their coverage is Envoy's own security
  advisories and releases.
- **A wrong CPE is a silent false-negative.** Where the NVD dictionary had no
  authoritative entry for the exact upstream project (e.g. Google `re2`,
  the zlib-ng *library*), we set `N/A` with a
  justification rather than assert a plausible-but-wrong CPE.
- **CPE-level matching is product-wide, not version-precise.** NVD's
  `virtualMatchString` returns all CVEs for the product; the release_date filter
  approximates version applicability but is not a substitute for reading each
  advisory's affected-version range. A finding is a *candidate* to triage, not a
  confirmed exposure. (Example: when we vendored gRPC, a gRPC-Go CVE surfaced
  under the `grpc:grpc` CPE even though we built gRPC C++ — exactly what the
  ignore-list/VEX is for.)
- **NVD CVSS coverage is incomplete.** A CVE with no CVSS score is not matched by
  the severity threshold; such CVEs are skipped (rare for the products here).
- **The per-PR snapshot is up to ~24 h stale.** The PR job scans the committed
  snapshot, not live NVD, so a CVE published *after* the last daily refresh is
  not seen on a PR until the next refresh commits. This is an intentional
  speed/reproducibility trade-off; the daily live `nvd-scan` (and its findings
  issue) is the always-current backstop. If the daily refresh stops committing
  (runner down for days), the snapshot silently ages — the `generated` field in
  `nvd-snapshot.json` records when it was last refreshed.
- **Snapshot integrity rides on branch protection, not signing.** Only the
  `nvd-scan` job (with `contents: write`) commits the snapshot to `master`; a
  poisoned snapshot would require write access to `master`, the same trust
  boundary as any other committed CI input. The snapshot only ever *suppresses*
  findings by omission — it can never inject a false dep version (versions come
  from `repositories.bzl`, not the snapshot). Re-running the daily live scan
  regenerates it deterministically and would surface any tampering as a diff.
