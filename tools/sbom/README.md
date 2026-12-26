# Dependency verification

Three layers, deliberately separate:

| Layer | Mechanism | Status | Blocks build? |
|---|---|---|---|
| **Curated SBOM gate** | `tools/generate-sbom.py` → grype on `sbom/pagespeed-1.1.spdx.json` | shipped | **yes** (per-PR Pool guards job + release backstop) |
| **Comprehensive scan** | `tools/sbom/dep-scan.sh` → syft + grype | this dir | **npm: yes** (`blocking-dep-scan`); images: no |
| **Transitive C/C++ matcher** | per-dep `cpe` + `release_date` + cached NVD feed | separate work (`cpp-cve-matcher`) | tracked elsewhere |

> The curated `generate-sbom.py` gate remains the blocking check for the
> **C/C++** surface. It verifies the committed `sbom/pagespeed-1.1.spdx.json`
> matches what `bazel/repositories.bzl` (+ the bundled admin-console deps)
> produce today, and fails the build on medium+ grype findings (with
> `sbom/pagespeed-1.1.vex.json` suppressions). This comprehensive scan is now
> **blocking for npm** (`blocking-dep-scan`, medium+, pinned DB) and
> report-only for images. The "no drift" payoff lands later, when these
> ground-truth surfaces are ratcheted in to *replace* the hand-curated SBOM rows.
> The transitive vendored C/C++ surface (Envoy / libwebp / optipng /
> …) is **not** covered here at all — it is handled by the separate
> `cpp-cve-matcher` work (an Envoy-style per-dep `cpe`+`release_date`+NVD model),
> because grype rarely matches CVEs off the `pkg:github` PURLs those deps carry.

## `dep-scan.sh` — report-only comprehensive scan

Generates SBOMs from **committed, deterministic inputs** and scans with grype:

| Surface | Input (deterministic) | Status |
|---|---|---|
| **npm** | **every** committed lockfile — `pagespeed/system/console/pnpm-lock.yaml` (shipped admin-console SPA), `test/browser/`, `test/browser/hydration/` (and its `next-app/` and `nuxt-app/`), `tools/stress/loadtest_collect/`, `tools/js-minify-corpus/bundle-fixtures/` (`package-lock.json`) | covered, **blocking at medium+** |
| **images** (`--images`) | the **built package-test images** from the local docker cache — `mps-smoke-nginx`, `package-test-test-ubuntu-apache`, `package-test-test-rocky-apache` (a production-representative base OS + Apache/nginx with the actual shipped `.deb` / `.rpm` / `ngx_pagespeed` `.so` installed on top — `test/package-test/Dockerfile.*`) | covered, build-machine only |
| **cargo** | — | **n/a** — 1.1 ships no Rust (no `Cargo.toml` / `Cargo.lock` in the tree) |
| **.NET** | the shipped **`.nupkg`** / publish output (the `aspnetcore` middleware + `WeAmpSite`), **NOT** a dev-time `dotnet restore` (that undercounts and the NativeAssets are injected by the build) | **deferred** to a post-build scan |
| **transitive C/C++** | Bazel external repos — Envoy's `cpe`+`release_date`+NVD model | **out of scope here**, handled by the separate `cpp-cve-matcher` work |

It scans **only** each committed lockfile (copied into an isolated temp dir),
never a project tree — a `dir:` scan pulls in whatever `node_modules` / `obj` /
`bin` happen to be present (a .NET project dir was observed cataloging 744 npm
pkgs) — and it never generates a lockfile at scan time (a generated lockfile can
resolve differently than what the build pins).

**Images are the real shipped C/C++ surface, not a base-image proxy.** We scan
the package-test images *after the actual `.deb`/`.rpm`/`.so` is installed* (so
the scan sees the apt/dnf + built-module layer the product adds), and we
deliberately do **not** scan the `pagespeed1.1-dev` build image or the bare
`ubuntu:22.04` / `rockylinux:9` base layers — a base/build image is false
confidence. The images are scanned from the local docker cache, so `--images`
only produces results on the build machine where they exist (after a release
build); an absent image shows a **not built** row, and `--images` fails when none
of the images exists.

### npm scope and its two silent-hole guards

The npm surface list lives in `NPM_LOCKFILES` in `dep-scan.sh`. Two guards exist
because both holes were real:

- **Coverage** (`assert_npm_coverage`): the registered list is cross-checked
  against `git ls-files`. The scan originally covered only the admin-console
  lockfile, so three committed `package-lock.json` files went unscanned for the
  whole report-only life of the gate while the summary table looked complete.
  An unregistered lockfile is now a loud row and a gate hit.
- **Dev dependencies** (`SYFT_JAVASCRIPT_INCLUDE_DEV_DEPENDENCIES=true`): syft's
  `package-lock.json` cataloger skips `"dev": true` entries by default. That
  reduced the js-minify corpus bundler to 1 of its 163 locked packages and the
  browser tests to 1 of 4 — both reporting a false `0/0/0/0`. Dev deps are in
  scope everywhere: a compromised dev/test toolchain runs on CI runners with
  repo credentials even though it ships nothing. `run_scan` additionally treats
  an empty catalog on a lockfile surface as a scan failure, not a clean result.

```sh
bash tools/sbom/dep-scan.sh                              # report-only, all surfaces
bash tools/sbom/dep-scan.sh --images                     # + built package-test images (build machine)
bash tools/sbom/dep-scan.sh --fail-on medium --surfaces npm   # the blocking gate (exits non-zero on findings)
# outputs: sbom/scan/<source>.spdx.json, <source>.grype.json, SUMMARY.md
# sbom/scan/ is gitignored — generated, never committed.
```

`--fail-on <sev>` switches to blocking mode; `--surfaces <csv>` restricts the
scanned set so still-report-only surfaces stay out of a gate. Blocking runs
**refuse to start** on an unpinned syft/grype — the gate reads grype's
`fix.state` enum and depends on syft's dev-dependency cataloging, so an
unpinned tool could fail it open.

### What is NOT a scan surface

`vendor/` is `.gitignored` and **generated** by `tools/vendor-deps.sh` (a Bazel
repo-cache plus a Cyclone checkout). Nothing in it is committed, so it does not
exist in a CI checkout. A `vendor/modpagespeed2/` tree may linger on a developer
box as a leftover of the pagespeed-optimizer Bazel `git_repository`
(1.1 no longer consumes 2.0 that way). It is a stale
copy of a *different repo's* source; its CVEs are pagespeed-optimizer's to fix and
are not actionable from this repo. Do not add it to `NPM_LOCKFILES`.

syft and grype are **pinned** (`SYFT_PIN` / `GRYPE_PIN` in the script; both
workflows install the same pins). The grype **DB posture differs by mode**:

- **report-only** (`dep-scan.yml`) uses the **live** DB, refreshed each run, so
  newly disclosed CVEs surface within a day. Results are therefore not
  byte-reproducible run-to-run — fine, because findings never fail this path.
  When the live DB cannot be fetched after three pauses, an older copy is used
  (grype's own, or the one in `DEP_SCAN_FALLBACK_DB_DIR`: the nightly scan gives
  the pinned DB) and the summary prints its date.
- **blocking** (`blocking-dep-scan`) uses the **pinned** DB in
  `tools/sbom/grype-db-pin.json`, imported by `tools/sbom/provision-grype-db.sh`
  into a job-local `GRYPE_DB_CACHE_DIR` with `GRYPE_DB_AUTO_UPDATE=false` — the
  snapshotted feed a blocking gate needs. A gate whose verdict depends on the day
  would redden in-flight PRs that changed nothing. To bump the pin: take the
  current archive from `grype db list -o raw`, update `path`/`checksum`/`built`,
  and review it like any dependency bump.

Any
committed `sbom/*.vex.json` suppressions (the gate's
`sbom/pagespeed-1.1.vex.json`) are applied here too, so the report reflects the
same triaged reality as the blocking gate. Findings never change the exit status
of a report-only scan, but a scan that scanned nothing exits 4: the nightly scan
fails on it, and a pull request gets a warning ("Dependency scan did not run").

## Workflow

Two workflows, mirroring pagespeed-optimizer:

The scheduled dependency-scan lane — the **report-only** live-DB sweep. Runs the
npm surface on every push/PR to `master` and on the nightly schedule. Runs on a dedicated
Linux x64 CI runner, self-installs the pinned
syft/grype (no third-party scanner action — same supply-chain-conservative
choice as the optimizer's source), writes the severity table to the Summary tab,
uploads SBOMs + grype reports, and files/closes a tracking issue. Findings
**never** fail the build.

CI's `blocking-dep-scan` job ("Blocking Dep Scan (npm)") —
the **blocking** npm gate: `dep-scan.sh --fail-on medium --surfaces npm` against
the pinned DB. Box-independent (any Linux x64 CI runner), no vendor tarball
or Docker.

> **Image-surface caveat.** The package-test images are scanned from the local
> docker cache and only exist there *after a release build*. No scheduled job
> builds them, so none scans them: run `--images` by hand where they were
> built. With no image at all it exits 4 instead of reporting a clean scan.
> This is why images are **not** in the blocking set. Scanning the packages
> instead adds nothing: syft finds one entry in a `.deb` or `.rpm`, the package
> itself, because its libraries are linked in. Those are the CVE matcher's job.

## Why report-only (the ratchet)

A raw scan surfaces a backlog, much of it not-applicable (vulnerable code not on
an execute path, dev/test-only deps). Failing on it immediately would wall every
PR. Instead:

1. Land report-only; the severity table appears on each run's Summary tab.
2. Triage findings into `sbom/*.vex.json` — `not_affected` + justification, or
   bump the real ones. A `not_affected` statement for a finding that has no
   fix yet should be time-boxed: put an `Expires: YYYY-MM-DD` marker at the
   start of its `impact_statement` (OpenVEX has no expiry field), and
   `tools/ci/validate-vex.py` — run before every grype invocation — fails the
   file once that date has passed, so the suppression gets re-evaluated
   instead of quietly outliving its evidence (`validate-vex.py --self-test`
   pins that behaviour; same convention as pagespeed-optimizer).
3. Once a surface is clean at medium+, flip it to blocking.

**npm has completed this ratchet.** Precondition checked before the flip: the
*widened* scan (all four committed lockfiles, dev deps included, pinned syft
1.44.0 / grype 0.112.0; re-verified on 0.121.2, 2026-11-13) reports `0/0/0/0` on every surface **without any VEX
suppression** — nothing was triaged away to make it green, and the two guards
above make a false green a failure rather than a pass. Images stay report-only
(see the caveat above). Note the surface-migration below is **not** a one-line
toggle: the curated gate scans the curated
   `generate-sbom.py` SBOM, a different package set than these per-source syft
   SBOMs. "Flipping" means moving a surface's source-of-truth from the curated
   list to the generated SBOM (and retiring the corresponding hand-maintained
   rows). That migration is the actual "no drift" win and is tracked as a later
   phase.

## Roadmap

- **Next:** scan the shipped **`.nupkg`** for the .NET surface (`aspnetcore`).
- **Then:** the transitive C/C++ matcher (`cpp-cve-matcher`) — per-dep
  `cpe`+`release_date`, cached NVD feed, completeness gate — for the vendored
  Envoy/libwebp/optipng/… tree, which grype's SBOM matcher cannot see.
- **Then:** migrate clean surfaces off the curated SBOM (the load-bearing "no
  drift" step).

## Release assets: SBOM and VEX

Each GitHub Release carries the SBOM and VEX as they exist at the release tag,
named `pagespeed-1.1-<version>.spdx.json` and `pagespeed-1.1-<version>.vex.json`
(`<version>` is the tag without the leading `v`, e.g.
`pagespeed-1.1-1.17.0.spdx.json`). Both are listed in `SHA256SUMS` and carry a
detached GPG signature (`.asc`) like the packages.

Verify, then scan the SBOM with the VEX applied:

```
sha256sum -c --ignore-missing SHA256SUMS
gpg --verify pagespeed-1.1-<version>.spdx.json.asc pagespeed-1.1-<version>.spdx.json
grype sbom:pagespeed-1.1-<version>.spdx.json --vex pagespeed-1.1-<version>.vex.json
```

## The ada pin record (`ada-pin.json`, `check-ada-pin.py`)

The ada URL library is built from a pinned release archive with a
hand-written BUILD file, `third_party/ada.BUILD`. pagespeed-optimizer and
mod_pagespeed pin the same release with the same BUILD file, byte for byte.
`ada-pin.json` records the pin in one place (version, archive URL and
SHA-256, BUILD file SHA-256), so the two repositories can be compared with
each other, and `check-ada-pin.py` (a CI step next to the SBOM checks)
fails when the record and the tree disagree:

- the pin itself (pagespeed-optimizer: the `ada` `http_archive` in
  `MODULE.bazel`; mod_pagespeed: `ADA_VERSION` and `ADA_SHA` in
  `bazel/repositories.bzl`);
- the SHA-256 of `third_party/ada.BUILD` (a one-byte edit fails);
- the patches applied on top of the release, if any (see "Patches on top of
  the release" below);
- the archive `tools/url-corpus/generate.py` downloads, when that file is
  present.

A tree with neither an ada pin nor `ada-pin.json` passes; one with only one
of them fails, and so does one that keeps `third_party/ada.BUILD` or a
`third_party/ada-*.patch` without a pin the check can read. The name
`http_archive` must be bound once, to the rule from
`@bazel_tools//tools/build_defs/repo:http.bzl`, and the ada rule takes no
`*` or `**` argument and sets only `name`, `url` or `urls`, `sha256`,
`strip_prefix`, `build_file`, `patches` and `patch_args` (an allowlist: any
other attribute, such as `files` or `strip_components`, fails); `urls`, when
used, is a list of exactly one literal URL. Whenever `third_party/ada.BUILD`
exists, `ada-pin.json` must exist too. The corpus generator is parsed with
Python's `ast` module (a syntax error fails), and the check requires exactly
this of it: the name `ADA` is bound once, by one module-level `ADA = {...}`
dict literal whose keys are all string constants (no `**` unpack), and is
only ever read as the first positional argument of `fetch()`; `build_ada()`
calls `fetch()` at least once and always with `ADA` itself as that argument;
`fetch` is defined once, at module level, never rebound and only ever
called; no attribute is named `ADA` or `fetch`; and the file uses none of
`globals`, `locals`, `vars`, `getattr`, `setattr`, `delattr`, `exec`, `eval`,
`compile` (`re.compile` apart, while `re` is bound only by `import re`),
`__import__`, `__dict__`, `__builtins__`, `__setattr__`, `__delattr__` or
`__globals__` (as a name or an attribute), no attribute named `modules`, no
`from sys import modules`, and no import of `builtins`, `importlib` or
`__main__`. What
`fetch()`'s own body does with its argument is left to review.
`--self-test` runs the check against broken copies of the tree and fails
unless each one is caught.

To bump ada: change the pin (and `third_party/ada.BUILD` if needed) and the
corpus generator, regenerate the record with
`tools/sbom/check-ada-pin.py --print > tools/sbom/ada-pin.json`, regenerate the
URL corpus, and make the same change in both repositories. ada joins this
repository's SBOM and THIRD-PARTY-NOTICES (with the CPE
`cpe:2.3:a:ada-url:ada:<version>:*:*:*:*:*:*:*`, which is what grype matches
C and C++ advisories against) once a shipped build links it; from then on a
bump regenerates those too.

### Patches on top of the release

A change we need before ada releases it is carried as a patch file in
`third_party/`, named in the `ada` `http_archive`'s `patches` with
`patch_args = ["-p1"]` (no other patch attribute is accepted). The record
lists each patch with four fields:

- `path` and `sha256`: checked against the file, so a one-byte edit fails;
- `upstream`: a link to the change the patch carries;
- `drop_when`: when to remove it, normally the first ada release that
  contains the change.

`--print` derives `path` and `sha256` from the tree and copies `upstream` and
`drop_when` from the committed record; write those two by hand for a new
patch. The corpus generator builds the release without the patches, on
purpose: the corpus is then an answer key from unpatched ada, and the corpus
tests check the patched build against it. Both repositories carry the same
patch files and the same record. To drop a patch: remove the file, its
`patches` entry and its record entry together, in both repositories.

Carried now:

- `ada-4.1.1-idna-long-label-perf.patch` (`src/ada_idna.cpp` only): punycode
  encoding and the canonical ordering of combining marks take O(n log n) in
  the label length instead of O(n^2), with the same output. It is the idna
  library change 8085c16, merged upstream as ff0825083
  ([ada-url/idna#112](https://github.com/ada-url/idna/pull/112)), applied
  to ada's copy of idna. Drop it at the first ada release that
  contains that change or its upstream equivalent.
