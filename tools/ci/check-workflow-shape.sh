#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Workflow-shape gate (BLOCKING, part of the "Public-tree hygiene gate" CI
# job). Keeps the caller/reusable-workflow split described in
# docs/ci/pipelines.md intact: the build fleet is reachable only through this
# repository's reusable workflows pinned to master (or ci-dev), so a pull
# request can never steer its own code onto a fleet runner.
#
# Usage: tools/ci/check-workflow-shape.sh [tree-root]   (default: repo root)
#
# Rules, applied to .github/workflows/*.yml, *.yaml and *.yml.example:
#   (a) no workflow may use the pull_request_target trigger;
#   (b) a workflow whose on: block has any trigger other than workflow_call
#       is a CALLER: every job must either be a `uses:` of
#       We-Amp/mod_pagespeed/.github/workflows/<file>.yml@master or
#       @ci-dev (and carry no runs-on/steps), or be an aggregate gate job
#       pinned to a hosted label (no fleet label, no routing expression).
#       Files listed in tools/ci/workflow-shape-allowlist.txt are exempt
#       from this rule only;
#   (c) no local-path `uses: ./.github/workflows/...`: a pull request could
#       edit the callee in the same commit, defeating the pinned-ref
#       boundary;
#   (d) in a workflow_call workflow every runs-on is either a hosted label
#       (ubuntu-latest, ubuntu-24.04, ubuntu-24.04-arm, windows-2022,
#       macos-15, macos-latest) or exactly the fork/Dependabot routing
#       expression with a fleet class (fleet-heavy, fleet-heavy-fast
#       (never in pipeline-pr.yml: the full and nightly tiers only),
#       fleet-light, fleet-light-native, fleet-windows, fleet-iis,
#       fleet-hyperv), or the switch routing expression, which also sends
#       the job to the hosted side while the FLEET_ENABLED variable is
#       'false'. A job routed by the plain
#       expression must carry one of the four fleet guards of
#       docs/ci/pipelines.md (the FLEET_ENABLED kill switch in its general,
#       fleet-only or dispatch-only form, or the fleet-iis form that adds
#       FLEET_IIS_ENABLED; a job routed to fleet-iis or fleet-hyperv must carry the last) verbatim as its if:, the general form optionally
#       narrowed by `&& needs.changes.outputs.<name> == 'true'` (and the
#       job iis-sys-tests-retry of pipeline-pr.yml, alone, by exactly
#       `&& needs.iis-sys-tests.outputs.failure_class == 'infra'`), or
#       prefixed by `!cancelled() && needs.<job>.result == 'success' && `
#       (in the module release lane the prefix may also hold the term
#       `needs.adopt.outputs.adopted != 'true' && `, which an adopting run
#       uses to skip the job; without `!cancelled()` that term alone may
#       precede the guard).
#       The fleet-only and fleet-iis guards also have a switch form that
#       tests `!= 'false'` (unset means on). A job routed by the switch
#       expression carries no guard: it always runs, hosted or on the fleet;
#       its if: is empty or just `needs.changes.outputs.<name> == 'true'`.
#       The release lane keeps the plain expression and the original guards.
#       In pipeline-pr.yml only, the queue routing expression replaces both:
#       the same choice plus `|| needs.changes.outputs.route != 'fleet'`
#       (a missing or empty route means hosted), and every build runner job
#       there lists `changes` in its `needs:` (the queue-route check); the
#       fleet-iis job also carries `needs.changes.outputs.route == 'fleet'`
#       in its guard;
#   (f) in a workflow_call workflow: a top-level `permissions:` block is
#       required and must grant no write access; write access to GitHub (a
#       `: write` permission, plain or quoted, or write-all) is allowed only
#       at job level on a job that runs on a hosted label; a fleet-routed job
#       is read-only. The permissions parser is indentation-bound (jobs at two
#       spaces, job keys at four), like the rest of this gate;
#   (g) in every workflow: a job-level `environment:` and any
#       `secrets.<NAME>` reference (the job's own token, secrets.GITHUB_TOKEN,
#       excepted) are allowed only on a job that runs on a hosted label; a
#       fleet-routed job never names an environment or reads a secret;
#       Applied to every workflow. A job that calls another workflow may pass
#       secrets only to a callee listed in SECRET_CALLEES (the module release
#       lane; the fleet-hyperv gates get none). `secrets: inherit`, `secrets[` and
#       `toJSON(secrets`, and a secret in an expression outside the jobs (a
#       workflow-level env: block), are refused;
#   (release-env) in pipeline-release-module.yml: each job with `environment: release`
#       carries an if: that contains
#       needs.version.outputs.dry_run == 'false',
#       needs.version.outputs.candidate != 'true' and
#       needs.version.outputs.rehearsal != 'true', so a dry run, a candidate
#       run and a rehearsal (which run on master) never reach the
#       environment even if its tag policy were loosened;
#       in nginx-org-rebuild.yml (dispatched on master, so the environment
#       admits master for it): each job with `environment: release` carries
#       needs.plan.outputs.dry_run == 'false' in its if:, and the lane's own
#       event guard, module_tag and checkouts are pinned (see "release-env,
#       the nginx.org lane" below);
#   (adopt-shape) in pipeline-release-module.yml, when it has an `adopt` job:
#       the jobs whose if: contains needs.adopt.outputs.adopted != 'true' are
#       exactly the adoptable jobs of `release_adopt.py schema --print` (a new
#       build job that forgets the condition would rebuild and replace adopted
#       bytes; a new adoptable job missing from the schema would fail
#       `validate`); every artifact a job WITHOUT that condition downloads
#       (download-artifact name or pattern, or a `*_artifact` input of a
#       called workflow) is one the adopting run holds, that is an artifact
#       of the re-uploaded set or one that a job without the condition
#       uploads; the artifacts the `adopt` job uploads are the
#       re-uploaded set plus adopt-binding; and the `validate` job downloads
#       every re-uploaded artifact (by name or pattern), because an adopting
#       run re-hashes each of them there;
#   (sign-secrets) in pipeline-release-module.yml, when it has an `adopt` job:
#       in the jobs `windows-sign` and `msi-sign`, every `secrets.<NAME>`
#       (secrets.GITHUB_TOKEN excepted) sits inside the step named exactly
#       `Sign`, and each job has exactly one such step. The adoption
#       pre-checks (the binding hash and the payload hashes) run in earlier
#       steps of these jobs and must run before any secret is readable; a
#       secret at job level (env:, with:) or in an earlier step would be
#       readable by them;
#   (env-tag-ref) in every workflow: a job that names an environment does so
#       on one line with a literal name (no mapping form, no expression), and
#       each job with `environment: release` has a one-line if: with no ||,
#       always(, failure( or cancelled( (bar !cancelled()), no group right
#       after ${{ and no compared group (`(...) == false`), that carries
#       startsWith(github.ref, 'refs/tags/ in its one-line if:, so a run on a
#       branch never requests the environment (in pipeline-release-module.yml
#       also github.ref == format('refs/tags/{0}', needs.version.outputs.tag),
#       and the if: starts with ${{ !cancelled() && );
#       the one exception is nginx-org-rebuild.yml, whose release jobs run on
#       the ref its event-guard job pins (a module-v* tag, or exactly
#       refs/heads/master); an environment spelled release in another case
#       is refused (GitHub matches the names without regard to case); and such
#       a workflow (and nginx-org-rebuild.yml) has no workflow-level
#       defaults: and only standard shells (bash, pwsh, powershell, sh, cmd,
#       python), so no custom shell can skip a guard script;
#   (repo-ref) in every workflow: a `uses:` of this repository
#       (We-Amp/mod_pagespeed/..., owner and name in any case), at job or step
#       level, names @master or @ci-dev and no other ref; @ci-dev only in a job
#       whose one-line if: carries github.ref == 'refs/heads/ci-dev' as a term
#       of its own (between ${{ or && and && or }}), with no ||, no negation
#       other than !cancelled() and !=, and no always(, failure( or bare
#       cancelled(. A called workflow runs under its caller's ref, so a
#       ci-dev callee may run only under refs/heads/ci-dev, never as master;
#   (yaml-alias) in every workflow's jobs: section, no YAML anchor or alias
#       on a job or on a job-level key other than steps: and env:, and no
#       `<<:` merge key: the gate reads the text and cannot resolve them;
#   (e) topology token scan of .github/ and tools/ci/: no LAN (RFC1918) IP
#       literals, no ".home" names, no ":9090", no "self-hosted", and none
#       of the retired runner-label words as standalone tokens (the bare
#       word "pool" only under .github/, see the scan below).
#   (cache-auth) in .github/ and tools/: a build container gets the remote
#       cache alias only through tools/ci/remote-cache-docker-args.sh, which
#       adds the optional credentials mount with it; a bare
#       `--add-host=bazel-remote-cache` elsewhere fails, except on a line
#       marked `# predates remote-cache-docker-args.sh` (the fallback for a
#       release tag cut before the helper existed).
#   (release-cache) in the files that build release packages
#       (RELEASE_BUILD_FILES): the shared remote cache is not named (the
#       runner variables, the alias, the helper, a --remote_cache with a
#       value), every Bazel flag list with a ci config or the Windows config
#       turns it off behind that config (`--remote_cache=
#       --remote_upload_local_results=false`), and the disk cache,
#       the Windows output root and the output base and repository cache of a
#       vendor step are release-only directories (tools/vendor-deps.sh runs
#       with CI_BAZEL_REPO_CACHE empty). Every
#       listed file must exist;
#   (container-name) in every workflow: the literal prefix of a container
#       name (a `NAME=` value or a `--name` value, up to the first `$`, quote
#       or space) is used by one job only, so no job's `docker rm -f` of its
#       own name can remove another job's container on a shared daemon.
#   (slsa) the one reusable workflow from outside this repository: a job
#       whose uses: names slsa-framework/slsa-github-generator must name
#       exactly .github/workflows/generator_generic_slsa3.yml@v<X.Y.Z> (a
#       version tag, not a commit: the generator checks its own ref and
#       refuses anything else) and sit in a file of SLSA_CALLERS (the release
#       lanes). The job has only the keys name, needs, if, permissions, uses
#       and with (no secrets:, no continue-on-error); its permissions are
#       exactly actions: read, id-token: write and contents: write (what the
#       generator's jobs declare), as a block; its with: keys are only
#       base64-subjects (required), provenance-name and upload-assets, which
#       must be false, so the provenance reaches a release only through the
#       lane's own release job. Such a job may hold those write permissions
#       (rule f) and is exempt from rule b (the nginx.org lane is a caller):
#       the generator's jobs run on GitHub-hosted runners, never on the
#       fleet. The adopt-shape rule counts the artifact named by its
#       provenance-name input as one it uploads.
#
# Rule (e) exclusions (same pattern as the public-tree hygiene gate, which
# excludes its own rules file):
#   .github/hygiene-rules.txt, .github/hygiene-hashed-tokens.txt
#   tools/ci/check-workflow-shape.sh   (this file: it carries the patterns)
#   tools/ci/testdata/workflow-shape/** (fixtures violate the rules on purpose)
#
# The gate is deliberately dependency-free (bash + grep + awk, bash 3.2
# compatible) and line-oriented: runs-on values must fit on one line.
#
# Fixtures and a test live in tools/ci/testdata/workflow-shape/ and
# tools/ci/test_check_workflow_shape.sh.

set -euo pipefail

# `grep -q` leaves at the first match. A writer in front of it can then get
# SIGPIPE, and pipefail turns the match into a failure, now and then. Count
# instead, which reads to the end; not into /dev/null, where GNU grep also
# stops at the first match.
grep() {
  case "${1:-}" in
    --*) command grep "$@" ;;
    -*q*) command grep "${1/q/c}" "${@:2}" | cat >/dev/null ;;
    *) command grep "$@" ;;
  esac
}

ROOT="${1:-}"
if [ -z "${ROOT}" ]; then
  ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
fi
cd "${ROOT}"

ALLOWLIST="tools/ci/workflow-shape-allowlist.txt"
WF_DIR=".github/workflows"

HOSTED_LABELS="ubuntu-latest ubuntu-24.04 ubuntu-24.04-arm windows-2022 macos-15 macos-latest"
FLEET_CLASSES="fleet-heavy fleet-heavy-fast fleet-light fleet-light-native fleet-windows fleet-iis fleet-hyperv"
TAB="$(printf '\t')"
# The fleet guard of docs/ci/pipelines.md, required verbatim as the if: of
# every job whose runs-on is the routing expression.
FLEET_GUARD_BODY="vars.FLEET_ENABLED == 'true' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]'))"
FLEET_GUARD="\${{ ${FLEET_GUARD_BODY} }}"
# Fleet-only jobs (privileged containers, a mounted container socket, a real
# kernel): the same switch, but a fork or Dependabot pull request skips them
# instead of falling back to a hosted runner.
FLEET_ONLY_GUARD="\${{ vars.FLEET_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}"
# Jobs of the fleet-iis class (no hosted twin): the fleet-only guard plus the
# FLEET_IIS_ENABLED switch, so they are skipped while no runner of the class
# is registered.
FLEET_IIS_GUARD="\${{ vars.FLEET_ENABLED == 'true' && vars.FLEET_IIS_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}"
# Dispatch-only fleet jobs (manual lanes): a workflow_dispatch is never a
# fork pull request.
FLEET_DISPATCH_GUARD="\${{ github.event_name == 'workflow_dispatch' && vars.FLEET_ENABLED == 'true' }}"

# The same guards for the tiers that move to the hosted side while the
# FLEET_ENABLED variable is 'false' (unset means on).
FLEET_ONLY_SWITCH_GUARD="\${{ vars.FLEET_ENABLED != 'false' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}"
FLEET_IIS_SWITCH_GUARD="\${{ vars.FLEET_ENABLED != 'false' && vars.FLEET_IIS_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) }}"
# The queue variants (pipeline-pr.yml): a merge group that holds a fork or
# Dependabot pull request is routed to hosted runners, so the fleet-iis job,
# which has no hosted twin, also requires the fleet route.
FLEET_IIS_QUEUE_GUARD="\${{ vars.FLEET_ENABLED != 'false' && vars.FLEET_IIS_ENABLED == 'true' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) && needs.changes.outputs.route == 'fleet' }}"
FLEET_ONLY_QUEUE_GUARD="\${{ vars.FLEET_ENABLED != 'false' && !(github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) && needs.changes.outputs.route == 'fleet' }}"
# 1 while a pipeline-pr.yml is being checked (queue routing forms only).
PR_WF=0

status=0
err() { echo "::error::$*" >&2; status=1; }

# --- allowlist (rule (b) exemption list) ------------------------------------
is_allowlisted() {
  local base="$1" line
  [ -f "${ALLOWLIST}" ] || return 1
  while IFS= read -r line || [ -n "${line}" ]; do
    line="${line%%#*}"
    line="$(printf '%s' "${line}" | tr -d '[:space:]')"
    [ -n "${line}" ] || continue
    [ "${line}" = "${base}" ] && return 0
  done < "${ALLOWLIST}"
  return 1
}

# --- parsers ------------------------------------------------------------------
# on: block trigger keys (first-level keys under a top-level on:). Prints
# INLINE and nothing else for the unsupported `on: [push]` one-line form.
on_triggers() {
  awk '
    /^[[:space:]]*#/ { next }
    /^(on|"on"|'"'"'on'"'"'):[[:space:]]*$/ { inon=1; next }
    /^(on|"on"|'"'"'on'"'"'):[[:space:]]*[^[:space:]]/ { print "INLINE"; inon=0 }
    inon && /^[^[:space:]#]/ { inon=0 }
    inon && /^  [A-Za-z_-]+:/ {
      key=$1; sub(/:$/, "", key); print key
    }
  ' "$1" | sort -u
}

# jobs: block, flattened to tab-separated records:
#   JOB <tab> <job-id> <tab> <line>
#   KEY <tab> <job-id> <tab> <key> <tab> <line> <tab> <value>
job_records() {
  awk -v tab="${TAB}" '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    injobs && /^  [^[:space:]]/ {
      job=$0; sub(/^  /, "", job); sub(/[ \t]*:.*$/, "", job); gsub(/["\047]/, "", job)
      printf "JOB%s%s%s%d\n", tab, job, tab, NR
      next
    }
    injobs && /^    ["\047]?[A-Za-z_-]+["\047]?[ \t]*:/ {
      line=$0
      key=$0; sub(/^    /, "", key); sub(/[ \t]*:.*$/, "", key); gsub(/["\047]/, "", key)
      sub(/^[[:space:]]*[^:]+:[[:space:]]*/, "", line)
      printf "KEY%s%s%s%s%s%d%s%s\n", tab, job, tab, key, tab, NR, tab, line
    }
  ' "$1"
}

# Jobs (and the workflow level, reported as job "-") that hold a `: write`
# permission, one per line: "<job> <tab> <line>". Line-oriented: a permissions
# block is the 4-space (job) or 0-space (workflow) `permissions:` key and the
# more deeply indented lines under it; `permissions: write-all` counts, and so
# does a quoted value (double or single quotes around write) or the one-line flow
# form (`permissions: { issues: write }`). Indentation-bound on purpose: jobs
# sit at two spaces and job keys at four, the style of this repository.
write_perm_records() {
  awk -v tab="${TAB}" '
    function haswrite(line) {
      sub(/[[:space:]]+#.*$/, "", line)
      # Also a value written on the line after its key (`contents:` then an
      # indented `write`).
      return (line ~ /write-all/ || line ~ /:[[:space:]]*[\047"]?write[\047"]?[[:space:]]*([,}]|$)/ || line ~ /^[[:space:]]*[\047"]?write[\047"]?[[:space:]]*$/)
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; inperm=0; job="-"; next }
    /^permissions:/ {
      inperm=1; indent=0; job="-"
      if (haswrite($0) || $0 ~ /^permissions:[[:space:]]*[\047"]?write[\047"]?[[:space:]]*(#.*)?$/) { printf "%s%s%d\n", job, tab, NR }
      next
    }
    injobs && /^[^[:space:]#]/ { injobs=0; inperm=0 }
    injobs && /^  [^[:space:]]/ { job=$1; sub(/:$/, "", job); inperm=0; next }
    injobs && /^    permissions:/ {
      inperm=1; indent=4
      if (haswrite($0) || $0 ~ /^    permissions:[[:space:]]*[\047"]?write[\047"]?[[:space:]]*(#.*)?$/) { printf "%s%s%d\n", job, tab, NR }
      next
    }
    inperm {
      match($0, /^[[:space:]]*/); cur=RLENGTH
      if (cur <= indent) { inperm=0; next }
      if (haswrite($0)) { printf "%s%s%d\n", job, tab, NR }
    }
  ' "$1"
}

# Jobs that name an environment or read a secret, one per line:
# "<job> <tab> <line> <tab> environment|secret". Line-oriented like the other
# parsers: a job is a 2-space key under jobs:, its `environment:` a 4-space key.
# secrets.GITHUB_TOKEN (the job's own token) is not a secret in this sense.
secret_env_records() {
  awk -v tab="${TAB}" '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    injobs && /^  [^[:space:]]/ { job=$1; sub(/:$/, "", job); next }
    injobs && /^    environment:/ { printf "%s%s%d%senvironment\n", job, tab, NR, tab }
    injobs {
      line=$0
      while (match(line, /secrets\.[A-Za-z_][A-Za-z0-9_]*/)) {
        name=substr(line, RSTART + 8, RLENGTH - 8)
        if (name != "GITHUB_TOKEN") { printf "%s%s%d%ssecret\n", job, tab, NR, tab }
        line=substr(line, RSTART + RLENGTH)
      }
    }
  ' "$1"
}

# Jobs with `environment: release` whose if: lacks a required condition, one
# per line: "<job> <tab> <line>". The if: is the job's 4-space `if:` key on one
# line, like the other parsers; a job with none is reported too.
release_env_if_records() {
  awk -v tab="${TAB}" '
    function flush() {
      if (job != "" && env_line > 0 && (!has_dry || !has_cand || !has_reh)) printf "%s%s%d\n", job, tab, env_line
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { flush(); injobs=0; job="" }
    injobs && /^  [^[:space:]]/ { flush(); job=$1; sub(/:$/, "", job); env_line=0; has_dry=0; has_cand=0; has_reh=0; next }
    injobs && /^    environment:[[:space:]]*["\047]?release["\047]?[[:space:]]*$/ { env_line=NR }
    injobs && /^    if:/ {
      if (index($0, "needs.version.outputs.dry_run == \047false\047")) has_dry=1
      if (index($0, "needs.version.outputs.candidate != \047true\047")) has_cand=1
      if (index($0, "needs.version.outputs.rehearsal != \047true\047")) has_reh=1
    }
    END { flush() }
  ' "$1"
}

# Facts for the env-tag-ref rule, one per line, tab separated: "<job> <line>
# <kind>", kind being "form" (an environment that is not a one-line literal
# name), "noref" (environment: release without the tag-ref term in its if:)
# or "notag" (pipeline-release-module.yml: without the term that binds the
# ref to the version job's tag).
env_tag_ref_records() { # FILE MODULE_LANE(0|1)
  awk -v tab="${TAB}" -v lane="$2" '
    function flush() {
      if (job != "" && rel_line > 0) {
        if (bypass) printf "%s%s%d%sbypass\n", job, tab, rel_line, tab
        if (!has_ref) printf "%s%s%d%snoref\n", job, tab, rel_line, tab
        else if (lane == 1 && !has_tag) printf "%s%s%d%snotag\n", job, tab, rel_line, tab
      }
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { flush(); injobs=0; job="" }
    injobs && /^  [^[:space:]]/ { flush(); job=$1; sub(/:$/, "", job); rel_line=0; has_ref=0; has_tag=0; bypass=0; next }
    injobs && /^    ["\047]?environment["\047]?[[:space:]]*:/ {
      v=$0; sub(/^[^:]*:[[:space:]]*/, "", v); sub(/[[:space:]]+#.*$/, "", v)
      if (v == "" || index(v, "${{") || index(v, "{") || v !~ /^["\047]?[A-Za-z0-9_-]+["\047]?$/) { printf "%s%s%d%sform\n", job, tab, NR, tab; next }
      gsub(/["\047]/, "", v)
      # GitHub matches environment names without regard to case: any other
      # spelling of release would be the same environment under a name the
      # rules below do not see.
      if (tolower(v) == "release" && v != "release") { printf "%s%s%d%sform\n", job, tab, NR, tab; next }
      if (v == "release") rel_line=NR
    }
    injobs && /^    if:/ {
      # Each term stands on its own between ${{ or && and && or }}, so a
      # negation or a wider expression around it does not count.
      if ($0 ~ /(\$\{\{ |&& )startsWith\(github\.ref, \047refs\/tags\/[A-Za-z0-9._-]*\047\)( &&| \}\})/) has_ref=1
      if ($0 ~ /&& github\.ref == format\(\047refs\/tags\/\{0\}\047, needs\.version\.outputs\.tag\)( &&| \}\})/) has_tag=1
      # The terms must all hold: no ||, no negation (!cancelled() and != aside)
      # and no status function that runs the job whatever they say
      # (!cancelled() only adds a condition).
      c=$0; gsub(/[[:space:]]+/, "", c); gsub(/!cancelled\(\)/, "", c); gsub(/!=/, "", c)
      if (index(c, "||") || index(c, "!") || index(c, "always(") || index(c, "failure(") || index(c, "cancelled(")) bypass=1
      # No wrapper around the terms: nothing opens a group right after ${{,
      # and no group is compared (`(... && true) == false` inverts them).
      if (index(c, "${{(") || index(c, ")==") || index(c, ")!=")) bypass=1
      # The module lane: the condition starts with ${{ !cancelled() && .
      if (lane == 1 && $0 !~ /^    if: \$\{\{ !cancelled\(\) && .* \}\}[[:space:]]*$/) bypass=1
    }
    END { flush() }
  ' "$1"
}

# Facts for the repo-ref rule, one per line, tab separated: "<job> <line>
# <uses value> <guarded 0|1>" for each uses: (job or step level) of a job,
# guarded being 1 when the job's one-line if: carries the ci-dev ref term
# (see the rule above).
repo_ref_records() {
  awk -v tab="${TAB}" '
    function flush(   i) { for (i = 1; i <= n; i++) printf "%s%s%s%s%s%s%d\n", job, tab, ln[i], tab, val[i], tab, guarded }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { flush(); injobs=0; job=""; n=0 }
    injobs && /^  [^[:space:]]/ { flush(); job=$1; sub(/:$/, "", job); n=0; guarded=0; next }
    injobs && /^    ["\047]?if["\047]?[[:space:]]*:/ {
      g = ($0 ~ /(\$\{\{ |&& )github\.ref == \047refs\/heads\/ci-dev\047( &&| \}\})/)
      c=$0; gsub(/[[:space:]]+/, "", c); gsub(/!cancelled\(\)/, "", c); gsub(/!=/, "", c)
      if (index(c, "||") || index(c, "!") || index(c, "always(") || index(c, "failure(") || index(c, "cancelled(")) g = 0
      if (index(c, "${{(") || index(c, ")==") || index(c, ")!=")) g = 0
      guarded = g
    }
    injobs && /^[[:space:]]+(-[[:space:]]+)?["\047]?uses["\047]?[[:space:]]*:/ {
      v=$0; sub(/^[^:]*:[[:space:]]*/, "", v); sub(/[[:space:]]+#.*$/, "", v); gsub(/["\047]/, "", v)
      n++; ln[n]=NR; val[n]=v
    }
    END { flush() }
  ' "$1"
}

# Facts for the adopt-shape rule, one per line, tab separated: "J <job> <gated>"
# for each job (gated is 1 when its if: contains the adoption condition), "D
# <job> <name or pattern>" for each artifact a job downloads and "U <job>
# <name>" for each artifact it uploads. Line-oriented like the other parsers:
# a job at two spaces, its if: at four, a step at six, a step's with: keys at
# ten, a called workflow'"'"'s inputs at six. An artifact name with an expression
# in it is given with the expression replaced by "*".
adopt_records() {
  awk -v tab="${TAB}" '
    function val(v) {
      sub(/^[^:]*:[[:space:]]*/, "", v); sub(/[[:space:]]+#.*$/, "", v); gsub(/["\047]/, "", v)
      while (match(v, /\$\{\{[^}]*\}\}/)) v = substr(v, 1, RSTART - 1) "*" substr(v, RSTART + RLENGTH)
      return v
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    injobs && /^  [^[:space:]]/ { job=$1; sub(/:$/, "", job); gated[job]=0; order[++n]=job; step=""; next }
    !injobs { next }
    /^    if:/ { if (index($0, "needs.adopt.outputs.adopted != \047true\047")) gated[job]=1; next }
    /^      - / { step="" }
    /uses:[[:space:]]*actions\/download-artifact@/ { step="D" }
    /uses:[[:space:]]*actions\/upload-artifact@/ { step="U" }
    /^          (name|pattern):/ && step != "" { print step tab job tab val($0); next }
    # A call of the SLSA generator uploads the artifact its provenance-name
    # input names (the slsa rule; uses: before with:).
    /^    uses:[[:space:]]*slsa-framework\/slsa-github-generator\// { slsa[job]=1; next }
    /^      provenance-name:/ && slsa[job] { print "U" tab job tab val($0); next }
    /^      [a-z_]+_artifact:/ { print "D" tab job tab val($0) }
    END { for (i = 1; i <= n; i++) print "J" tab order[i] tab gated[order[i]] }
  ' "$1"
}

# Problems with the adoption shape of a workflow file, one per line.
adopt_shape_problems() { # workflow file
  local wf="$1" schema recs kind a b gated_jobs adoptable reup j d u pat hit covered r
  if [ ! -f tools/ci/release_adopt.py ]; then
    echo "${wf} has an adopt job but tools/ci/release_adopt.py is missing"
    return 0
  fi
  if ! schema="$(python3 -I tools/ci/release_adopt.py schema --print 2>&1)"; then
    echo "release_adopt.py schema --print failed: $(printf '%s' "${schema}" | tr '\n' ' ')"
    return 0
  fi
  adoptable="$(printf '%s' "${schema}" | python3 -I -c 'import json,sys; print("\n".join(json.load(sys.stdin)["adoptable"]))')"
  reup="$(printf '%s' "${schema}" | python3 -I -c 'import json,sys; print("\n".join(json.load(sys.stdin)["reuploaded"]))')"
  recs="$(adopt_records "${wf}")"
  gated_jobs="$(printf '%s\n' "${recs}" | awk -F"${TAB}" '$1=="J" && $3=="1" {print $2}')"
  # (a) the gated set is the adoptable group.
  for j in ${gated_jobs}; do
    printf '%s\n' "${adoptable}" | grep -qxF -- "${j}" || echo "job '${j}' carries the adoption condition but is not in the adoptable group of release_adopt.py"
  done
  for j in ${adoptable}; do
    printf '%s\n' "${gated_jobs}" | grep -qxF -- "${j}" || echo "job '${j}' is adoptable but its if: lacks needs.adopt.outputs.adopted != 'true'"
  done
  # (b) what a job without the condition reads exists in an adopting run.
  set -f
  while IFS="${TAB}" read -r kind a b; do
    [ "${kind}" = D ] || continue
    printf '%s\n' "${gated_jobs}" | grep -qxF -- "${a}" && continue
    hit=0
    case "${b}" in
      *"*"*)
        # a pattern: no artifact that only an adoptable job uploads may match it, unless re-uploaded
        while IFS="${TAB}" read -r u d pat; do
          [ "${u}" = U ] || continue
          printf '%s\n' "${gated_jobs}" | grep -qxF -- "${d}" || continue
          # An upload name with an expression is covered when a re-uploaded
          # artifact fits it (the shape cannot list its values).
          covered=0
          for r in ${reup}; do
            # shellcheck disable=SC2254  # an upload name with an expression is a glob
            case "${r}" in ${pat}) covered=1 ;; esac
          done
          [ "${covered}" = 0 ] || continue
          # shellcheck disable=SC2254  # the download pattern is a glob on purpose
          case "${pat//\*/x}" in ${b}) echo "job '${a}' downloads '${b}', which matches '${pat}' that only the adoptable job '${d}' uploads and the adopting run does not re-upload"; hit=1 ;; esac
        done <<EOF
$(printf '%s\n' "${recs}")
EOF
        ;;
      *)
        printf '%s\n' "${reup}" | grep -qxF -- "${b}" && hit=1
        if [ "${hit}" = 0 ]; then
          while IFS="${TAB}" read -r u d pat; do
            [ "${u}" = U ] || continue
            printf '%s\n' "${gated_jobs}" | grep -qxF -- "${d}" && continue
            # shellcheck disable=SC2254  # an upload name with an expression is a glob
            case "${b}" in ${pat}) hit=1 ;; esac
          done <<EOF
$(printf '%s\n' "${recs}")
EOF
        fi
        [ "${hit}" = 1 ] || echo "job '${a}' downloads '${b}', which an adopting run holds neither as a re-uploaded artifact nor from a job it runs"
        ;;
    esac
  done <<EOF
$(printf '%s\n' "${recs}")
EOF
  set +f
  # (c) the adopt job uploads the re-uploaded set and the binding, nothing else.
  local ups want
  ups="$(printf '%s\n' "${recs}" | awk -F"${TAB}" '$1=="U" && $2=="adopt" {print $3}' | LC_ALL=C sort)"
  want="$(printf '%s\nadopt-binding\n' "${reup}" | LC_ALL=C sort)"
  [ "${ups}" = "${want}" ] || echo "the adopt job uploads $(printf '%s' "${ups}" | tr '\n' ' '), expected the re-uploaded artifacts of release_adopt.py and adopt-binding"
  # (d) validate downloads every re-uploaded artifact: an adopting run
  # re-hashes each of them there and fails on one it does not hold.
  local vdl
  vdl="$(printf '%s\n' "${recs}" | awk -F"${TAB}" '$1=="D" && $2=="validate" {print $3}')"
  set -f
  for r in ${reup}; do
    hit=0
    for pat in ${vdl}; do
      # shellcheck disable=SC2254  # a download pattern is a glob on purpose
      case "${r}" in ${pat}) hit=1 ;; esac
    done
    [ "${hit}" = 1 ] || echo "the validate job does not download the re-uploaded artifact '${r}', which an adopting run re-hashes there"
  done
  set +f
}

# Problems with where the signing jobs read secrets, one per line. See the
# (sign-secrets) rule above: the adoption pre-checks run in earlier steps of
# windows-sign and msi-sign and must run before any secret is readable, so a
# secret may appear only inside the one step named exactly `Sign`.
sign_secret_problems() { # workflow file
  awk '
    function flush() {
      if (job == "") return
      if (nsign != 1) printf "job \047%s\047 has %d steps named Sign, expected exactly one\n", job, nsign
      seen[job]=1
    }
    function stepname(l, re) { sub(re, "", l); sub(/[[:space:]]+$/, "", l); gsub(/^["\047]|["\047]$/, "", l); return l }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { flush(); injobs=0; job="" }
    injobs && /^  [^[:space:]]/ {
      flush(); job=$1; sub(/:$/, "", job)
      if (job != "windows-sign" && job != "msi-sign") job=""
      nsign=0; insteps=0; step=""; next
    }
    job == "" { next }
    /^    [A-Za-z_-]+:/ { insteps = ($0 ~ /^    steps:/); step="" }
    insteps && /^      - / {
      step="@unnamed"
      if ($0 ~ /^      - name:/) { step=stepname($0, "^      - name:[[:space:]]*"); if (step=="Sign") nsign++ }
    }
    insteps && /^        name:/ && step == "@unnamed" { step=stepname($0, "^        name:[[:space:]]*"); if (step=="Sign") nsign++ }
    {
      line=$0
      while (match(line, /secrets\.[A-Za-z_][A-Za-z0-9_]*/)) {
        name=substr(line, RSTART + 8, RLENGTH - 8)
        if (name != "GITHUB_TOKEN") {
          if (!insteps) printf "line %d: job \047%s\047 reads secrets.%s outside its steps\n", NR, job, name
          else if (step != "Sign") printf "line %d: job \047%s\047 reads secrets.%s outside the step named Sign\n", NR, job, name
        }
        line=substr(line, RSTART + RLENGTH)
      }
    }
    END { flush()
      if (!("windows-sign" in seen)) print "job \047windows-sign\047 is missing"
      if (!("msi-sign" in seen)) print "job \047msi-sign\047 is missing"
    }
  ' "$1"
}

# Callees of a call job that may be passed secrets. Each is a reusable workflow
# of this repository whose every job that reads a secret runs on a hosted label
# (rule g checks that file too). The two fleet-hyperv gates get none.
SECRET_CALLEES="pipeline-release-module.yml"

# The (slsa) rule: the SLSA generic generator, by version tag, and the files
# that may call it.
SLSA_GENERATOR_RE='^slsa-framework/slsa-github-generator/\.github/workflows/generator_generic_slsa3\.yml@v[0-9]+\.[0-9]+\.[0-9]+$'
SLSA_CALLERS="pipeline-release-module.yml nginx-org-rebuild.yml"
is_slsa_call() { # a `uses:` value
  printf '%s' "$1" | grep -qE "${SLSA_GENERATOR_RE}"
}
is_slsa_caller() { # a workflow file name
  local c
  for c in ${SLSA_CALLERS}; do [ "$1" = "${c}" ] && return 0; done
  return 1
}

# Problems with a call job of the SLSA generator (the slsa rule), one per
# line: the job's keys are only name, needs, if, permissions, uses and with
# (so no secrets:, continue-on-error, strategy or timeout); its permissions
# are exactly actions: read, id-token: write and contents: write (what the
# generator's jobs declare); its with: keys are only base64-subjects,
# provenance-name and upload-assets, base64-subjects is given and
# upload-assets is false. Line-oriented: job keys at four spaces, their
# values at six.
slsa_job_problems() { # workflow file, job id
  awk -v j="  $2:" '
    /^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($0 == j); next }
    !inj { next }
    /^[[:space:]]*#/ || /^[[:space:]]*$/ { next }
    /^    [^ ]/ {
      key = $0; sub(/^    /, "", key); sub(/[ \t]*:.*$/, "", key); gsub(/["\047]/, "", key)
      blk = key
      if (key !~ /^(name|needs|if|permissions|uses|with)$/) print "job key \047" key "\047 is not allowed on a call of the SLSA generator"
      if (key == "permissions" || key == "with") {
        v = $0; sub(/^    [^:]*:[[:space:]]*/, "", v); sub(/[[:space:]]+#.*$/, "", v)
        if (v != "") print key ": must be a block of one key per line"
      }
      next
    }
    /^      [^ ]/ && (blk == "permissions" || blk == "with") {
      line = $0; sub(/^      /, "", line); sub(/[[:space:]]+#.*$/, "", line); gsub(/["\047]/, "", line)
      k = line; sub(/[ \t]*:.*$/, "", k); v = line; sub(/^[^:]*:[[:space:]]*/, "", v)
      if (blk == "permissions") perm[k] = v
      else { w[k] = v; if (k !~ /^(base64-subjects|provenance-name|upload-assets)$/) print "with: key \047" k "\047 is not allowed" }
      next
    }
    END {
      np = 0; for (k in perm) np++
      if (np != 3 || perm["actions"] != "read" || perm["id-token"] != "write" || perm["contents"] != "write")
        print "permissions must be exactly actions: read, id-token: write and contents: write"
      if (!("base64-subjects" in w)) print "with: lacks base64-subjects"
      if (w["upload-assets"] != "false") print "with: lacks upload-assets: false; the lane'"'"'s release job attaches the provenance"
    }
  ' "$1"
}

is_secret_callee() { # a `uses:` value
  local f c
  f="${1##*/}"; f="${f%%@*}"
  case "${1}" in We-Amp/mod_pagespeed/.github/workflows/*) ;; *) return 1 ;; esac
  for c in ${SECRET_CALLEES}; do [ "${f}" = "${c}" ] && return 0; done
  return 1
}

# `secrets: inherit` (any spacing) on a job: "<job> <tab> <line>".
secret_inherit_records() {
  awk -v tab="${TAB}" '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    injobs && /^  [^[:space:]]/ { job=$1; sub(/:$/, "", job); next }
    /^[[:space:]]*secrets:[[:space:]]*[\047"]?inherit/ { printf "%s%s%d\n", job, tab, NR }
  ' "$1"
}

# Lines that index (`secrets[`) or serialise (`toJSON(secrets`) the secrets context.
secret_index_lines() {
  grep -nE 'secrets[[:space:]]*\[|(toJSON|toJson|tojson)[[:space:]]*\([[:space:]]*secrets' "$1" 2>/dev/null \
    | grep -vE '^[0-9]+:[[:space:]]*#' | cut -d: -f1 || true
}

# Lines outside the jobs: block that put a secret in an expression (an env:
# block at workflow level, a concurrency group, and so on).
toplevel_secret_lines() {
  awk '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    !injobs && /\$\{\{[^}]*secrets/ { print NR }
  ' "$1"
}

# True when the file has a top-level (zero-indent) `permissions:` key.
has_toplevel_permissions() {
  grep -qE '^permissions:' "$1"
}

is_hosted_label() {
  local l
  for l in ${HOSTED_LABELS}; do [ "$1" = "${l}" ] && return 0; done
  return 1
}

# Exactly the routing expression of docs/ci/pipelines.md: the fork/Dependabot
# choice with a hosted label on one side and a fleet class on the other.
is_fleet_route() {
  local v="$1" h f want
  for h in ${HOSTED_LABELS}; do
    for f in ${FLEET_CLASSES}; do
      want="\${{ (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) && '${h}' || '${f}' }}"
      [ "${v}" = "${want}" ] && return 0
    done
  done
  return 1
}

# The switch routing expression: the hosted side is chosen when the kill
# switch is off as well as for a fork or Dependabot pull request, so the job
# needs no guard. Not for the classes that have no hosted twin.
is_fleet_switch_route() {
  local v="$1" h f want
  for h in ${HOSTED_LABELS}; do
    for f in fleet-heavy fleet-heavy-fast fleet-light fleet-light-native fleet-windows; do
      want="\${{ (vars.FLEET_ENABLED == 'false' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]'))) && '${h}' || '${f}' }}"
      [ "${v}" = "${want}" ] && return 0
    done
  done
  return 1
}

# The only if: a switch-routed job may carry: none, or the path filter alone.
is_switch_if() {
  local v="$1" name
  [ -z "${v}" ] && return 0
  case "${v}" in
    "\${{ needs.changes.outputs."*" == 'true' }}")
      name="${v#\$\{\{ needs.changes.outputs.}"; name="${name% == \'true\' \}\}}"
      printf '%s' "${name}" | grep -qE '^[a-z][a-z_]*$' && return 0
      ;;
  esac
  return 1
}

# The fleet guard exactly, or the guard narrowed by a path filter: the guard
# in parentheses, then `&& needs.changes.outputs.<name> == 'true'`, where the
# `changes` job is the hosted job that diffs the pull request's files.
is_fleet_guard() {
  local v="$1" prefix="\${{ (${FLEET_GUARD_BODY}) && needs.changes.outputs." name
  [ "${v}" = "${FLEET_GUARD}" ] && return 0
  [ "${v}" = "\${{ needs.adopt.outputs.adopted != 'true' && (${FLEET_GUARD_BODY}) }}" ] && return 0
  case "${v}" in
    "${prefix}"*" == 'true' }}")
      name="$(printf '%s' "${v#"${prefix}"}" | sed "s/ == 'true' }}\$//")"
      printf '%s' "${name}" | grep -qE '^[a-z][a-z_]*$' && return 0
      ;;
  esac
  # A job that depends on a pair of build runner and hosted twin jobs: GitHub
  # skips a job whose ancestors include a skipped job unless its if: has a
  # status check, so the guard may be prefixed by `!cancelled()` and
  # `needs.<job>.result == 'success'` terms (at least one) that restore the
  # implicit success check:
  #   ${{ !cancelled() && needs.a.result == 'success' && (<guard>) }}
  local pre="\${{ !cancelled() && " post="(${FLEET_GUARD_BODY}) }}" mid
  case "${v}" in
    "${pre}"*"${post}")
      mid="${v#"${pre}"}"; mid="${mid%"${post}"}"
      printf '%s' "${mid}" | grep -qE "^((needs\.[a-z0-9-]+\.result == 'success'|needs\.adopt\.outputs\.adopted != 'true') && )+\$" && return 0
      ;;
  esac
  return 1
}

# A fleet-iis guard (either form) in parentheses, narrowed by a path filter:
# `&& needs.changes.outputs.<name> == 'true'`; in pipeline-pr.yml the job
# iis-sys-tests-retry alone may instead be narrowed by exactly
# `&& needs.iis-sys-tests.outputs.failure_class == 'infra'`.
is_iis_narrowed() { # <if value> <job id>
  local v="$1" job_name="${2:-}" g name guards
  if [ "${PR_WF}" = 1 ]; then guards=( "${FLEET_IIS_QUEUE_GUARD}" ); else guards=( "${FLEET_IIS_GUARD}" "${FLEET_IIS_SWITCH_GUARD}" ); fi
  for g in "${guards[@]}"; do
    g="${g#\$\{\{ }"; g="${g% \}\}}"
    case "${v}" in
      "\${{ (${g}) && needs.changes.outputs."*" == 'true' }}")
        name="${v#"\${{ (${g}) && needs.changes.outputs."}"; name="${name% == \'true\' \}\}}"
        printf '%s' "${name}" | grep -qE '^[a-z][a-z_]*$' && return 0
        ;;
      "\${{ (${g}) && needs.iis-sys-tests.outputs.failure_class == 'infra' }}")
        # The one retry job, narrowed by the class of the attempt it retries.
        [ "${PR_WF}" = 1 ] && [ "${job_name}" = "iis-sys-tests-retry" ] && return 0
        ;;
    esac
  done
  return 1
}

# A routing expression whose fleet class is fleet-iis or fleet-hyperv (both
# have no hosted twin and carry the same guard).
is_fleet_iis_route() {
  case "$1" in *"|| 'fleet-iis' }}"|*"|| 'fleet-hyperv' }}") return 0 ;; esac
  return 1
}

# The queue routing expression of pipeline-pr.yml: the switch expression plus
# `|| needs.changes.outputs.route != 'fleet'` inside the hosted condition, so a
# missing or empty route means hosted. Not for the classes with no hosted twin.
is_fleet_queue_route() {
  local v="$1" h f want
  for h in ${HOSTED_LABELS}; do
    for f in fleet-heavy fleet-light fleet-light-native fleet-windows; do
      want="\${{ (vars.FLEET_ENABLED == 'false' || (github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) || needs.changes.outputs.route != 'fleet') && '${h}' || '${f}' }}"
      [ "${v}" = "${want}" ] && return 0
      # fleet-heavy may also name its priority label for merge-group runs.
      if [ "${f}" = "fleet-heavy" ]; then
        tail="|| 'fleet-heavy' }}"
        want="${want%"${tail}"}|| (github.event_name == 'merge_group' && 'fleet-heavy-mq' || 'fleet-heavy') }}"
        [ "${v}" = "${want}" ] && return 0
      fi
    done
  done
  return 1
}

# The queue form of the fork routing expression, for the fleet-only classes
# (no hosted twin, or a hosted twin that is not a degraded copy): fleet-iis and
# fleet-hyperv, and any other class a fleet-only job names.
is_fleet_iis_queue_route() {
  local v="$1" h f want
  for h in ${HOSTED_LABELS}; do
    for f in ${FLEET_CLASSES}; do
      want="\${{ ((github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]')) || needs.changes.outputs.route != 'fleet') && '${h}' || '${f}' }}"
      [ "${v}" = "${want}" ] && return 0
    done
  done
  return 1
}

# YAML anchors, aliases and merge keys the gate cannot resolve, one line number
# per hit, in the jobs: section: on a job (its key or value), on any job-level
# key other than steps: and env: (their value or its continuation lines), and
# every `<<:` merge key. Anchored step lists and env maps stay allowed.
yaml_alias_lines() {
  awk '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs = 1; next }
    injobs && /^[^[:space:]#]/ { injobs = 0 }
    !injobs { next }
    /^[[:space:]-]*["\047]?<<["\047]?[[:space:]]*:/ { print NR; next }
    /^  [^[:space:]]/ { key = ""; if ($0 ~ /^  [&*]/ || $0 ~ /:[[:space:]]*[&*]/) print NR; next }
    /^    [^[:space:]]/ {
      key = $0; sub(/^    /, "", key); sub(/[ \t]*:.*$/, "", key); gsub(/["\047]/, "", key)
      if (key ~ /^[&*-]/) { print NR; next }
      v = $0; sub(/^    [^:]*:/, "", v)
      if (key != "steps" && key != "env" && v ~ /(^|[[:space:],\[{])[&*][A-Za-z0-9_-]/) print NR
      next
    }
    /^     / && key != "" && key != "steps" && key != "env" && $0 ~ /^[[:space:]]*(- )?[&*][A-Za-z0-9_-]|:[[:space:]]*[&*][A-Za-z0-9_-]/ { print NR }
  ' "$1"
}

# --- workflow scan ------------------------------------------------------------
shopt -s nullglob
WORKFLOWS=( "${WF_DIR}"/*.yml "${WF_DIR}"/*.yaml "${WF_DIR}"/*.yml.example )
if [ ${#WORKFLOWS[@]} -eq 0 ]; then
  err "${WF_DIR}: no workflow files found"
fi

for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  base="$(basename "${wf}")"

  # (a) no pull_request_target, not even in a comment.
  if grep -n 'pull_request_target' "${wf}" >/dev/null 2>&1; then
    err "${wf}: pull_request_target is forbidden (rule a): $(grep -n 'pull_request_target' "${wf}" | head -1)"
  fi

  # (c) no local-path workflow reuse.
  if grep -nE 'uses["'\'']?[[:space:]]*:[[:space:]]*["'\'']?\./\.github/workflows/' "${wf}" >/dev/null 2>&1; then
    err "${wf}: local-path reusable workflow reference is forbidden (rule c): $(grep -nE 'uses["'\'']?[[:space:]]*:[[:space:]]*["'\'']?\./\.github/workflows/' "${wf}" | head -1)"
  fi

  # (yaml-alias) anchors, aliases and merge keys the gate cannot resolve.
  while IFS= read -r al; do
    [ -n "${al}" ] || continue
    err "${wf}:${al}: YAML anchor, alias or merge key on a job or on a job key other than steps/env; the gate cannot resolve it (yaml-alias)"
  done <<EOT
$(yaml_alias_lines "${wf}")
EOT

  triggers="$(on_triggers "${wf}")"
  if printf '%s\n' "${triggers}" | grep -qx 'INLINE'; then
    err "${wf}: inline on: form is not supported by this gate; use block style"
    continue
  fi
  if [ -z "${triggers}" ]; then
    err "${wf}: could not parse the on: block"
    continue
  fi

  records="$(job_records "${wf}")"

  PR_WF=0
  [ "${base}" = "pipeline-pr.yml" ] && PR_WF=1
  if printf '%s\n' "${triggers}" | grep -qx 'workflow_call'; then
    # Reusable workflow. (d) every runs-on is a hosted label or exactly the
    # routing expression.
    while IFS=$'\t' read -r kind job key lineno val; do
      { [ "${kind}" = "KEY" ] && [ "${key}" = "runs-on" ]; } || continue
      if [ -z "${val}" ]; then
        err "${wf}:${lineno}: multi-line runs-on is not supported by this gate (job '${job}')"
      elif [ "${PR_WF}" = 1 ] && [[ "${val}" == *"'fleet-heavy-fast'"* ]]; then
        # The long-job runner subset is for the full and nightly tiers only.
        err "${wf}:${lineno}: job '${job}' names the fleet-heavy-fast class, which pipeline-pr.yml may not use; it is reserved for the long jobs of the full and nightly tiers (rule d)"
      elif [ "${PR_WF}" = 1 ] && { is_fleet_route "${val}" || is_fleet_switch_route "${val}"; }; then
        err "${wf}:${lineno}: runs-on '${val}' is the routing expression without the queue route term; pipeline-pr.yml requires the queue routing expression (rule d)"
      elif ! is_hosted_label "${val}" && ! is_fleet_route "${val}" && ! is_fleet_switch_route "${val}" \
           && ! { [ "${PR_WF}" = 1 ] && { is_fleet_queue_route "${val}" || is_fleet_iis_queue_route "${val}"; }; }; then
        err "${wf}:${lineno}: runs-on '${val}' is neither a hosted label nor the routing expression with a fleet class (rule d)"
      elif is_fleet_switch_route "${val}" || is_fleet_queue_route "${val}"; then
        if_val="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="KEY" && $2==j && $3=="if" {print $5}')"
        if ! is_switch_if "${if_val}"; then
          err "${wf}:${lineno}: switch-routed job '${job}' may carry no if: or only a needs.changes.outputs.<name> == 'true' path filter (rule d)"
        fi
      elif is_fleet_route "${val}" || is_fleet_iis_queue_route "${val}"; then
        # A fleet job carries the fleet guard verbatim as its if: (the
        # FLEET_ENABLED kill switch, docs/ci/pipelines.md).
        if_val="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="KEY" && $2==j && $3=="if" {print $5}')"
        if is_fleet_iis_route "${val}"; then
          route_class="${val%\' \}\}}"; route_class="${route_class##*\'}"
          if [ "${PR_WF}" = 1 ]; then
            if [ "${if_val}" != "${FLEET_IIS_QUEUE_GUARD}" ] && ! is_iis_narrowed "${if_val}" "${job}"; then
              err "${wf}:${lineno}: ${route_class} job '${job}' must carry the fleet-iis queue guard (FLEET_IIS_ENABLED and the fleet route) verbatim as its if: (rule d)"
            fi
          elif [ "${if_val}" != "${FLEET_IIS_GUARD}" ] && [ "${if_val}" != "${FLEET_IIS_SWITCH_GUARD}" ] && ! is_iis_narrowed "${if_val}" "${job}"; then
            err "${wf}:${lineno}: ${route_class} job '${job}' must carry the fleet-iis guard (FLEET_IIS_ENABLED) verbatim as its if: (rule d)"
          fi
        elif [ "${PR_WF}" = 1 ]; then
          if [ "${if_val}" != "${FLEET_ONLY_QUEUE_GUARD}" ]; then
            err "${wf}:${lineno}: fleet job '${job}' in pipeline-pr.yml must carry the fleet-only queue guard (the fleet route term) verbatim as its if: (rule d)"
          fi
        elif ! is_fleet_guard "${if_val}" \
           && [ "${if_val}" != "${FLEET_ONLY_GUARD}" ] \
           && [ "${if_val}" != "${FLEET_ONLY_SWITCH_GUARD}" ] \
           && [ "${if_val}" != "${FLEET_DISPATCH_GUARD}" ]; then
          err "${wf}:${lineno}: fleet job '${job}' does not carry a fleet guard verbatim as its if: (rule d)"
        fi
      fi
    done <<EOF
${records}
EOF

    # (f) a reusable workflow declares a top-level permissions block (a
    # called job otherwise inherits the caller's whole token), and write
    # permissions sit only on hosted jobs.
    if ! has_toplevel_permissions "${wf}"; then
      err "${wf}: reusable workflow has no top-level permissions: block; declare a read-only one (contents: read) so a job cannot inherit the caller's token (rule f)"
    fi
    while IFS=$'\t' read -r wjob wline; do
      [ -n "${wjob}" ] || continue
      if [ "${wjob}" = "-" ]; then
        err "${wf}:${wline}: workflow-level write permission in a reusable workflow; keep it read-only and raise write on a hosted job (rule f)"
        continue
      fi
      wruns="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${wjob}" '$1=="KEY" && $2==j && $3=="runs-on" {print $5}')"
      wuses="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${wjob}" '$1=="KEY" && $2==j && $3=="uses" {print $5}')"
      # The SLSA generator's jobs run on hosted runners (the slsa rule).
      if [ -z "${wruns}" ] && is_slsa_call "${wuses}"; then
        continue
      fi
      if ! is_hosted_label "${wruns}"; then
        err "${wf}:${wline}: job '${wjob}' holds a write permission but does not run on a hosted label (rule f)"
      fi
    done <<EOF
$(write_perm_records "${wf}")
EOF
  fi

  # (g) secrets and environments, every workflow. An environment and a secret
  # belong to hosted jobs only; a call of another workflow may pass secrets
  # only to a callee on SECRET_CALLEES; no secrets: inherit; no secrets
  # indexing or serialising; no secret in a workflow-level expression.
  while IFS=$'\t' read -r sjob sline skind; do
    [ -n "${sjob}" ] || continue
    sruns="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${sjob}" '$1=="KEY" && $2==j && $3=="runs-on" {print $5}')"
    if [ -z "${sruns}" ]; then
      # A job without runs-on is a call of another workflow.
      suses="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${sjob}" '$1=="KEY" && $2==j && $3=="uses" {print $5}')"
      if ! is_secret_callee "${suses}"; then
        err "${wf}:${sline}: call job '${sjob}' passes a ${skind} to '${suses}', which is not on the secret-callee list (rule g)"
      fi
    elif ! is_hosted_label "${sruns}"; then
      err "${wf}:${sline}: job '${sjob}' names an ${skind} but does not run on a hosted label (rule g)"
    fi
  done <<EOF
$(secret_env_records "${wf}")
EOF
  # (release-env) only the module lane has a candidate mode; the nginx.org
  # lane's release jobs have their own guards.
  if [ "${base}" = "pipeline-release-module.yml" ]; then
    while IFS=$'\t' read -r sjob sline; do
      [ -n "${sjob}" ] || continue
      err "${wf}:${sline}: job '${sjob}' names environment release but its if: lacks needs.version.outputs.dry_run == 'false', needs.version.outputs.candidate != 'true' or needs.version.outputs.rehearsal != 'true' (rule release-env)"
    done <<EOF
$(release_env_if_records "${wf}")
EOF
  fi
  # (env-tag-ref) a job of the release environment refuses a branch ref in its
  # if:, so no deployment is requested from one. nginx-org-rebuild.yml runs its
  # release jobs on the ref its event guard pins instead.
  et_lane=0
  [ "${base}" != "pipeline-release-module.yml" ] || et_lane=1
  et_guarded=0
  if [ "${base}" = "nginx-org-rebuild.yml" ]; then
    # The ref pin must be in the event-guard job itself.
    et_eg="$(awk '/^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($1 == "event-guard:") } /^[^[:space:]#]/ { inj = 0 } inj && !/^[[:space:]]*#/ { print }' "${wf}")"
    # shellcheck disable=SC2016  # literal workflow text
    if printf '%s\n' "${et_eg}" | grep -qF '          [[ "$REF" =~ ^refs/tags/module-v[0-9]+\.[0-9]+\.[0-9]+$ ]] \' \
      || { printf '%s\n' "${et_eg}" | grep -qxF '          ALLOWED_REFS: "refs/heads/master"' \
           && printf '%s\n' "${et_eg}" | grep -qE '^          \[ "\$REF" = "\$ALLOWED_REFS" \] \|\| \{ .*exit 1; \}$'; }; then
      et_guarded=1
    fi
  fi
  # A workflow with a job of the release environment, and the nginx.org lane,
  # take no workflow-level defaults: and no shell other than the standard
  # ones: a custom shell (`shell: 'true {0}'`) would skip every guard script.
  if [ "${base}" = "nginx-org-rebuild.yml" ] \
    || grep -qiE '^    ["'"'"']?environment["'"'"']?[[:space:]]*:[[:space:]]*["'"'"']?release["'"'"']?[[:space:]]*(#.*)?$' "${wf}"; then
    if grep -qE '^["'"'"']?defaults["'"'"']?[[:space:]]*:' "${wf}"; then
      err "${wf}: a workflow with a job of the release environment takes no workflow-level defaults: (rule env-tag-ref)"
    fi
    et_sh="$(grep -nE '^[[:space:]]+["'"'"']?shell["'"'"']?[[:space:]]*:' "${wf}" | grep -vE '^[0-9]+:[[:space:]]+shell:[[:space:]]*(bash|pwsh|powershell|sh|cmd|python)[[:space:]]*(#.*)?$' || true)"
    [ -z "${et_sh}" ] || err "${wf}: a workflow with a job of the release environment runs only the standard shells (bash, pwsh, powershell, sh, cmd, python): ${et_sh} (rule env-tag-ref)"
  fi
  while IFS=$'\t' read -r sjob sline skind; do
    [ -n "${sjob}" ] || continue
    case "${skind}" in
      form) err "${wf}:${sline}: job '${sjob}' names its environment in a form the gate cannot read; write \`environment: <name>\` on one line, and the release environment as \`release\` in lower case (rule env-tag-ref)" ;;
      noref)
        [ "${et_guarded}" = 1 ] && continue
        err "${wf}:${sline}: job '${sjob}' names environment release but its if: lacks startsWith(github.ref, 'refs/tags/...') (rule env-tag-ref)" ;;
      bypass) err "${wf}:${sline}: job '${sjob}' names environment release but its if: has ||, a negation, always(, failure( or cancelled( (other than !cancelled() and !=), a group right after \${{ or a compared group, or (in the module lane) does not start with \${{ !cancelled() && , any of which can bypass its ref terms (rule env-tag-ref)" ;;
      notag) err "${wf}:${sline}: job '${sjob}' names environment release but its if: lacks github.ref == format('refs/tags/{0}', needs.version.outputs.tag) (rule env-tag-ref)" ;;
    esac
  done <<EOF
$(env_tag_ref_records "${wf}" "${et_lane}")
EOF
  if [ "${base}" = "pipeline-release-module.yml" ] && grep -q '^  adopt:[[:space:]]*$' "${wf}"; then
    while IFS= read -r aprob; do
      [ -n "${aprob}" ] || continue
      err "${wf}: ${aprob} (adopt-shape)"
    done <<EOF
$(adopt_shape_problems "${wf}")
EOF
    while IFS= read -r sprob; do
      [ -n "${sprob}" ] || continue
      err "${wf}: ${sprob} (sign-secrets)"
    done <<EOF
$(sign_secret_problems "${wf}")
EOF
  fi
  while IFS=$'\t' read -r sjob sline; do
    [ -n "${sjob}" ] || continue
    err "${wf}:${sline}: 'secrets: inherit' on '${sjob}': pass secrets one by one (rule g)"
  done <<EOF
$(secret_inherit_records "${wf}")
EOF
  while IFS=$'\t' read -r sline; do
    [ -n "${sline}" ] || continue
    err "${wf}:${sline}: secrets indexed or serialised; name each secret as secrets.NAME (rule g)"
  done <<EOF
$(secret_index_lines "${wf}")
EOF
  while IFS=$'\t' read -r sline; do
    [ -n "${sline}" ] || continue
    err "${wf}:${sline}: a secret in a workflow-level expression (outside jobs); read secrets in a hosted job (rule g)"
  done <<EOF
$(toplevel_secret_lines "${wf}")
EOF

  # (repo-ref) every workflow: this repository's workflows and actions by
  # @master, or by @ci-dev only under refs/heads/ci-dev.
  while IFS="${TAB}" read -r rjob rline rval rguard; do
    [ -n "${rjob}" ] || continue
    rlow="$(printf '%s' "${rval}" | tr '[:upper:]' '[:lower:]')"
    case "${rlow}" in we-amp/mod_pagespeed/*|we-amp/mod_pagespeed@*) ;; *) continue ;; esac
    case "${rval}" in
      *@master) ;;
      *@ci-dev)
        [ "${rguard}" = 1 ] || err "${wf}:${rline}: job '${rjob}' uses '${rval}' but its if: does not carry github.ref == 'refs/heads/ci-dev' as a term of its own (no ||, no negation): a ci-dev callee must never run under another ref (rule repo-ref)" ;;
      *) err "${wf}:${rline}: job '${rjob}' uses '${rval}': this repository's workflows and actions are named @master, or @ci-dev under refs/heads/ci-dev, never another ref (rule repo-ref)" ;;
    esac
  done <<EOF
$(repo_ref_records "${wf}")
EOF

  # (slsa) every workflow: a call of the SLSA generator names the generic
  # generator by version tag, from a release lane, and never uploads itself.
  while IFS="${TAB}" read -r kind job key lineno val; do
    { [ "${kind}" = "KEY" ] && [ "${key}" = "uses" ]; } || continue
    case "${val}" in
      *slsa-framework/slsa-github-generator/*) ;;
      *) continue ;;
    esac
    if ! is_slsa_call "${val}"; then
      err "${wf}:${lineno}: job '${job}' uses '${val}'; only .github/workflows/generator_generic_slsa3.yml@v<X.Y.Z> of the SLSA generator is allowed, by version tag (slsa)"
    elif ! is_slsa_caller "${base}"; then
      err "${wf}:${lineno}: job '${job}' calls the SLSA generator, which only the release lanes (${SLSA_CALLERS}) may call (slsa)"
    else
      while IFS= read -r sprob; do
        [ -n "${sprob}" ] || continue
        err "${wf}:${lineno}: job '${job}' calls the SLSA generator: ${sprob} (slsa)"
      done <<EOT
$(slsa_job_problems "${wf}" "${job}")
EOT
    fi
  done <<EOF
${records}
EOF

  if printf '%s\n' "${triggers}" | grep -qvx 'workflow_call'; then
    # Caller workflow. (b) unless allowlisted.
    if ! is_allowlisted "${base}"; then
      while IFS= read -r job; do
        [ -n "${job}" ] || continue
        uses_val="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="KEY" && $2==j && $3=="uses" {print $5}')"
        runson_val="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="KEY" && $2==j && $3=="runs-on" {print $5}')"
        has_steps="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="KEY" && $2==j && $3=="steps" {print "1"}')"
        jline="$(printf '%s\n' "${records}" | awk -F"${TAB}" -v j="${job}" '$1=="JOB" && $2==j {print $3}')"
        if [ -n "${uses_val}" ]; then
          # The SLSA generator is checked by the slsa rule.
          if ! printf '%s' "${uses_val}" | grep -qE '^We-Amp/mod_pagespeed/\.github/workflows/[A-Za-z0-9._-]+\.yml@(master|ci-dev)$' \
             && ! is_slsa_call "${uses_val}"; then
            err "${wf}:${jline}: caller job '${job}' uses '${uses_val}', not this repository's reusable workflow @master/@ci-dev (rule b)"
          fi
          if [ -n "${runson_val}" ] || [ -n "${has_steps}" ]; then
            err "${wf}:${jline}: caller job '${job}' mixes uses: with runs-on/steps (rule b)"
          fi
        else
          # Gate-job carve-out: an aggregate job (e.g. the CI gate reading
          # needs.*.result) may run inline, but only on a hosted label.
          if [ -z "${runson_val}" ]; then
            err "${wf}:${jline}: caller job '${job}' has neither uses: nor a hosted runs-on (rule b)"
          elif ! is_hosted_label "${runson_val}"; then
            err "${wf}:${jline}: caller job '${job}' runs-on '${runson_val}': callers never address the fleet, only hosted labels are allowed (rule b)"
          fi
        fi
      done <<EOF
$(printf '%s\n' "${records}" | awk -F"${TAB}" '$1=="JOB" {print $2}')
EOF
    fi
  fi
done

# --- queue-guard-reads-default-branch ----------------------------------------
# The merge-queue guard (docs/ci/pipelines.md, "Merge-queue runs") must read
# its classifier from the default branch, never from the queued tree. In
# pipeline-pr.yml (and any workflow that names the classifier):
#   - the `changes` job holds exactly one step named QG_STEP; the first three
#     steps after the actions/checkout step (which carries no env:) are the
#     push-ref step (QG_PUSH_STEP: a push is accepted only on the default
#     branch or ci-dev), the dispatch-actor step (QG_DISP_STEP: a dispatch made
#     by github-actions[bot] is refused) and QG_STEP, in this order, each in
#     its exact spec form (qg_push_expected, qg_disp_expected);
#   - that step has only the keys name, id (queue), if, env and run (keys compared after
#     unquoting), the exact if: `github.event_name == 'merge_group'`, a run:
#     block that is exactly one of the two allowed bodies below, and env keys
#     from the allowed set only; the `changes` job defines no other env keys;
#   - outside that step, no non-comment line names `queue_fork_gua...` (the
#     test script excepted), and the `changes` job has no glob or brace
#     expansion under tools/ci/ (path-filter grep patterns excepted), no
#     find/xargs/source/dot-invocation and no GITHUB_ENV/GITHUB_PATH write;
#   - BASH_ENV, PATH and GIT_DIR/GIT_WORK_TREE/GIT_CONFIG* are not set at
#     workflow level or in the `changes` job;
#   - the `vendor` job has `needs:` containing `changes` and either no `if:`
#     or exactly VENDOR_IF (the fleet scope, see the fleet-scope rule).
QG_STEP="Classify the merge group"
QG_IF="        if: github.event_name == 'merge_group'"
QG_PAT='(^|[^_A-Za-z0-9])queue_fork_guard\.sh'
QG_ENV_ALLOWED=" GH_TOKEN BASE HEAD_SHA HEAD_REF DEFAULT_BRANCH GITHUB_REPOSITORY "
# shellcheck disable=SC2016  # the text to match carries literal ${...}
QG_SET='set -euo pipefail'
# shellcheck disable=SC2016
QG_FETCH='git fetch --no-tags origin "+refs/heads/${DEFAULT_BRANCH}:refs/remotes/origin/${DEFAULT_BRANCH}"'
# shellcheck disable=SC2016
QG_SHOW='git show "origin/${DEFAULT_BRANCH}:tools/ci/queue_fork_guard.sh" > "${RUNNER_TEMP}/qfg.sh"'
# shellcheck disable=SC2016
QG_RUN='rc=0; bash "${RUNNER_TEMP}/qfg.sh" || rc=$?'
# Exit 0 = trusted (fleet), 3 = untrusted (hosted), anything else refuses.
# shellcheck disable=SC2016
QG_CASE='case "${rc}" in 0) echo route=fleet;; 3) echo route=hosted;; *) exit 1;; esac >> "$GITHUB_OUTPUT"'
QG_BODY_FULL="$(printf '%s\n%s\n%s\n%s\n%s' "${QG_SET}" "${QG_FETCH}" "${QG_SHOW}" "${QG_RUN}" "${QG_CASE}")"
QG_BODY_MIN="${QG_BODY_FULL}"
# shellcheck disable=SC2016
VENDOR_IF='    if: ${{ needs.changes.outputs.fleet == '"'true'"' }}'
QG_PUSH_STEP="Refuse pushes that are not on the default branch"
QG_DISP_STEP="Refuse dispatches made with a workflow token"
# Expected text of the push-ref step and of the dispatch-actor step.
qg_push_expected() {
  # shellcheck disable=SC2016  # the text to match carries literal ${...}
  printf '%s\n' \
    "      - name: ${QG_PUSH_STEP}" \
    "        if: github.event_name == 'push'" \
    '        env:' \
    '          REF: ${{ github.ref }}' \
    '          DEFAULT_BRANCH: ${{ github.event.repository.default_branch }}' \
    '        run: |' \
    '          set -euo pipefail' \
    '          case "${REF}" in "refs/heads/${DEFAULT_BRANCH}"|refs/heads/ci-dev) ;; *) echo "::error::push on ${REF} is not allowed in this pipeline"; exit 1;; esac'
}
qg_disp_expected() {
  # shellcheck disable=SC2016
  printf '%s\n' \
    "      - name: ${QG_DISP_STEP}" \
    "        if: github.event_name == 'workflow_dispatch'" \
    '        env:' \
    '          ACTOR: ${{ github.actor }}' \
    '        run: |' \
    '          set -euo pipefail' \
    '          [ "${ACTOR}" != "github-actions[bot]" ] || { echo "::error::dispatches made with a workflow token are not allowed"; exit 1; }'
}
qg_err() { err "${wf}: $1 (queue-guard-reads-default-branch)"; }

# job_block <file> <job>: the lines of one top-level job.
job_block() {
  awk -v j="  $2:" '/^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($0 == j) } inj { print }' "$1"
}
# env_keys <indent>: the keys of an `env:` block at that indent (stdin).
env_keys() {
  awk -v ind="$1" '
    $0 == ind "env:" { e = 1; next }
    e {
      if ($0 ~ /^[[:space:]]*#/ || $0 ~ /^[[:space:]]*$/) next
      if (substr($0, 1, length(ind) + 2) == ind "  ") {
        k = $0; sub(/^ +/, "", k); sub(/:.*/, "", k); gsub(/["\047]/, "", k); print k
      } else e = 0
    }'
}

for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  mentions="$(grep -E "${QG_PAT}" "${wf}" | grep -vcE '^[[:space:]]*#' || true)"
  if [ "$(basename "${wf}")" != "pipeline-pr.yml" ] && [ "${mentions}" = "0" ]; then
    continue
  fi
  job="$(job_block "${wf}" changes)"
  n_steps="$(printf '%s\n' "${job}" | grep -cxF "      - name: ${QG_STEP}" || true)"
  if [ "${n_steps}" != "1" ]; then
    qg_err "the changes job must hold exactly one step named '${QG_STEP}' (found ${n_steps})"
    continue
  fi
  step="$(printf '%s\n' "${job}" | awk -v n="      - name: ${QG_STEP}" '
    /^      - / { instep = ($0 == n) }
    instep { print }')"
  keys="$(printf '%s\n' "${step}" | grep -E '^        ["'\'']?[A-Za-z_-]+["'\'']?:' | sed -E 's/^ +["'\'']?([A-Za-z_-]+)["'\'']?:.*/\1/' | sort | tr '\n' ' ')"
  if [ "${keys}" != "env id if run " ]; then
    qg_err "the guard step must have exactly the keys name, id, if, env and run (found: name ${keys})"
  fi
  if [ "$(printf '%s\n' "${step}" | grep -cxF "        id: queue")" != "1" ]; then
    qg_err "the guard step must carry exactly: id: queue"
  fi
  if [ "$(printf '%s\n' "${step}" | grep -cxF "${QG_IF}")" != "1" ]; then
    qg_err "the guard step must carry exactly: ${QG_IF# }"
  fi
  body="$(printf '%s\n' "${step}" | awk '
    $0 == "        run: |" { inrun = 1; next }
    inrun { if ($0 ~ /^          /) print; else if ($0 !~ /^[[:space:]]*$/) inrun = 0 }' | sed -E 's/^          //')"
  if [ "${body}" != "${QG_BODY_FULL}" ] && [ "${body}" != "${QG_BODY_MIN}" ]; then
    qg_err "the guard step's run: block must be only: ${QG_SET}, the fresh default-branch fetch, ${QG_SHOW}, ${QG_RUN} and ${QG_CASE}"
  fi

  # Position: right after actions/checkout come the push-ref step, the
  # dispatch-actor step and the guard step, in this order, in the spec form.
  after_checkout="$(printf '%s\n' "${job}" | grep -E '^      - ' | awk '/^      - uses: actions\/checkout@/ { f = 1; next } f { print; if (++n == 3) exit }' | tr '\n' '|')"
  if [ "${after_checkout}" != "      - name: ${QG_PUSH_STEP}|      - name: ${QG_DISP_STEP}|      - name: ${QG_STEP}|" ]; then
    qg_err "the first steps after the actions/checkout step of the changes job must be '${QG_PUSH_STEP}', '${QG_DISP_STEP}' and '${QG_STEP}', in this order"
  fi
  for spec in push disp; do
    if [ "${spec}" = push ]; then sname="${QG_PUSH_STEP}"; sexp="$(qg_push_expected)"; else sname="${QG_DISP_STEP}"; sexp="$(qg_disp_expected)"; fi
    sblk="$(printf '%s\n' "${job}" | awk -v n="      - name: ${sname}" '/^      - / { instep = ($0 == n) } instep { print }' | grep -vE '^[[:space:]]*(#|$)' || true)"
    if [ "${sblk}" != "${sexp}" ]; then
      qg_err "the step '${sname}' must be present in the changes job in exactly the spec form (no other key or command)"
    fi
  done
  if printf '%s\n' "${job}" | awk '/^      - / { c = ($0 ~ /^      - uses: actions\/checkout@/) } c { print }' | grep -qE '^        ["'\'']?env["'\'']?:'; then
    qg_err "the actions/checkout step of the changes job must not set env:"
  fi

  # env: only the spec's keys on the job and on the guard step.
  for k in $(printf '%s\n' "${job}" | env_keys "    ") $(printf '%s\n' "${step}" | env_keys "        "); do
    case "${QG_ENV_ALLOWED}" in *" ${k} "*) ;; *) qg_err "env key '${k}' is not one of the guard's inputs (changes job or guard step)" ;; esac
  done
  top="$(awk '/^jobs:/ { exit } { print }' "${wf}")"
  if printf '%s\n%s\n' "${top}" "${job}" | grep -qE '^[[:space:]]*["'\'']?(BASH_ENV|PATH|GIT_DIR|GIT_WORK_TREE|GIT_CONFIG[A-Za-z_]*)["'\'']?[[:space:]]*:'; then
    qg_err "BASH_ENV, PATH and GIT_DIR/GIT_WORK_TREE/GIT_CONFIG* must not be set at workflow level or in the changes job"
  fi

  # No other read of the script, in any spelling, outside the guard step.
  rest="$(awk -v n="      - name: ${QG_STEP}" '
    $0 == n { skip = 1; next }
    skip && (/^      - / || /^  [A-Za-z0-9_-]+:/ || /^[A-Za-z]/) { skip = 0 }
    !skip { print }' "${wf}" | grep -vE '^[[:space:]]*#')"
  if printf '%s\n' "${rest}" | sed 's/test_queue_fork_guard\.sh//g' | grep -q 'queue_fork_gua'; then
    qg_err "queue_fork_gua... is named outside the guard step; never read the queued tree's copy"
  fi
  cjob="$(printf '%s\n' "${rest}" | awk '/^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($0 == "  changes:") } inj { print }')"
  if printf '%s\n' "${cjob}" | grep -vE 'grep -q?E ' | grep -qE 'tools/ci/[^[:space:]]*([*?{[]|\$[{(])'; then
    qg_err "a glob, brace or interpolated path under tools/ci/ in the changes job"
  fi
  if printf '%s\n' "${cjob}" | grep -qE '(^|[^A-Za-z0-9_./-])(find|xargs|source)([[:space:]]|$)|(^|[[:space:];&|(]|run:[[:space:]]*)\.[[:space:]]+[^[:space:]]|GITHUB_ENV|GITHUB_PATH'; then
    qg_err "find, xargs, source, a dot-invocation or a GITHUB_ENV/GITHUB_PATH write in the changes job"
  fi

  # vendor waits for changes, with no if: that could skip it.
  if [ "$(basename "${wf}")" = "pipeline-pr.yml" ]; then
    vjob="$(job_block "${wf}" vendor)"
    if [ -z "${vjob}" ]; then
      qg_err "no vendor job"
    else
      if ! printf '%s\n' "${vjob}" | grep -qE '^    needs:[[:space:]]*(changes|\[.*\bchanges\b.*\])[[:space:]]*$' &&
        ! { printf '%s\n' "${vjob}" | grep -qE '^    needs:[[:space:]]*$' && printf '%s\n' "${vjob}" | grep -qxE '      - changes'; }; then
        qg_err "the vendor job must have needs: changes"
      fi
      # The only if: vendor may carry is the fleet scope of the changes job
      # (the fleet-scope rule below pins the step that sets it).
      vifs="$(printf '%s\n' "${vjob}" | grep -E '^    ["'\'']?if["'\'']?[[:space:]]*:' || true)"
      if [ -n "${vifs}" ] && [ "${vifs}" != "${VENDOR_IF}" ]; then
        qg_err "the vendor job may have no if: or exactly: ${VENDOR_IF# }"
      fi
    fi
  fi
done

# --- fleet-scope ---------------------------------------------------------------
# The fleet scope of the PR tier (docs/ci/pipelines.md, "CI_SCOPE") decides
# whether `vendor`, and with it every fleet job, runs. Its decision script must
# be read from the default branch, never from the tree under test, and
# workflow_dispatch must never reach it. The docs lane classifier
# (tools/ci/docs_only.sh) is read by that script, from the default branch
# too, so no workflow names it. In pipeline-pr.yml (and any workflow that
# names either script):
#   - the `changes` job holds exactly one step named FS_STEP, in exactly the
#     spec form of fs_expected (comment and blank lines aside): no other key,
#     env key or command, and the inline workflow_dispatch branch;
#   - the step comes right after the merge-queue guard step (so after the
#     three pinned steps and before the path-filter diff step);
#   - the `changes` job publishes `fleet` and `heavy` from that step;
#   - outside that step, no non-comment line names `pr_tier_scope.sh` (the
#     test script excepted), and no non-comment line anywhere names
#     `docs_only.sh` (its test script excepted).
FS_STEP="Decide the fleet scope"
FS_PAT='(^|[^_A-Za-z0-9])pr_tier_scope\.sh'
DO_PAT='docs_only\.sh'
fs_expected() {
  # shellcheck disable=SC2016  # the text to match carries literal ${...}
  printf '%s\n' \
    "      - name: ${FS_STEP}" \
    '        id: scope' \
    '        env:' \
    '          GH_TOKEN: ${{ github.token }}' \
    '          CI_SCOPE: ${{ vars.CI_SCOPE }}' \
    '          DOCS_LANE: ${{ vars.DOCS_LANE }}' \
    '          DEFAULT_BRANCH: ${{ github.event.repository.default_branch }}' \
    '          SHA: ${{ github.sha }}' \
    '          BEFORE_SHA: ${{ github.event.before }}' \
    '          BASE: ${{ github.event.pull_request.base.sha || github.event.merge_group.base_sha }}' \
    "          FORK_OR_BOT: \${{ github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]') }}" \
    "          PR_FULL: \${{ github.event_name == 'pull_request' && contains(github.event.pull_request.labels.*.name, 'ci:pr-full') }}" \
    '        run: |' \
    '          set -euo pipefail' \
    '          out="${RUNNER_TEMP}/fleet-scope.txt"' \
    '          case "${GITHUB_EVENT_NAME}" in' \
    "            workflow_dispatch) printf 'fleet=true\\nheavy=true\\n' > \"\${out}\" ;;" \
    '            *)' \
    '              if git show "origin/${DEFAULT_BRANCH}:tools/ci/pr_tier_scope.sh" > "${RUNNER_TEMP}/pr_tier_scope.sh" 2>/dev/null &&' \
    '                bash "${RUNNER_TEMP}/pr_tier_scope.sh" > "${out}" &&' \
    "                [ \"\$(grep -cxE '(fleet|heavy)=(true|false)' \"\${out}\")\" = 2 ] && [ \"\$(wc -l < \"\${out}\")\" -eq 2 ]; then" \
    '                :' \
    '              else' \
    '                echo "::warning::fleet scope undecided; running the full PR tier"' \
    "                printf 'fleet=true\\nheavy=true\\n' > \"\${out}\"" \
    '              fi ;;' \
    '          esac' \
    '          cat "${out}" >> "$GITHUB_OUTPUT"'
}
fs_err() { err "${wf}: $1 (fleet-scope)"; }

for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  # The docs lane classifier is read by pr_tier_scope.sh alone; any workflow
  # that names it (its test script aside) could run the tree's copy.
  if sed 's/test_docs_only\.sh//g' "${wf}" | grep -vE '^[[:space:]]*#' | grep -qE "${DO_PAT}"; then
    err "${wf}: docs_only.sh is named in a workflow; only pr_tier_scope.sh reads it, from the default branch (docs-lane)"
  fi
  fs_mentions="$(grep -E "${FS_PAT}" "${wf}" | grep -vcE '^[[:space:]]*#' || true)"
  qg_mentions="$(grep -E "${QG_PAT}" "${wf}" | grep -vcE '^[[:space:]]*#' || true)"
  if [ "$(basename "${wf}")" != "pipeline-pr.yml" ] && [ "${fs_mentions}" = "0" ] && [ "${qg_mentions}" = "0" ]; then
    continue
  fi
  job="$(job_block "${wf}" changes)"
  n_steps="$(printf '%s\n' "${job}" | grep -cxF "      - name: ${FS_STEP}" || true)"
  if [ "${n_steps}" != "1" ]; then
    fs_err "the changes job must hold exactly one step named '${FS_STEP}' (found ${n_steps})"
  else
    sblk="$(printf '%s\n' "${job}" | awk -v n="      - name: ${FS_STEP}" '/^      - / { instep = ($0 == n) } instep { print }' | grep -vE '^[[:space:]]*(#|$)' || true)"
    if [ "${sblk}" != "$(fs_expected)" ]; then
      fs_err "the step '${FS_STEP}' must be in exactly the spec form (no other key, env key or command; workflow_dispatch decided inline)"
    fi
    # Right after the merge-queue guard step, when the job has one (its own
    # rule reports a missing guard step).
    if printf '%s\n' "${job}" | grep -qxF "      - name: ${QG_STEP}"; then
      next_step="$(printf '%s\n' "${job}" | grep -E '^      - ' | awk -v g="      - name: ${QG_STEP}" 'f { print; exit } $0 == g { f = 1 }')"
      if [ "${next_step}" != "      - name: ${FS_STEP}" ]; then
        fs_err "the step '${FS_STEP}' must come right after '${QG_STEP}' (before the path-filter diff)"
      fi
    fi
  fi
  for o in fleet heavy; do
    if ! printf '%s\n' "${job}" | grep -qxF "      ${o}: \${{ steps.scope.outputs.${o} }}"; then
      fs_err "the changes job must publish '${o}: \${{ steps.scope.outputs.${o} }}'"
    fi
  done
  # No other read of the script, in any spelling, outside the scope step.
  rest="$(awk -v n="      - name: ${FS_STEP}" '
    $0 == n { skip = 1; next }
    skip && (/^      - / || /^  [A-Za-z0-9_-]+:/ || /^[A-Za-z]/) { skip = 0 }
    !skip { print }' "${wf}" | grep -vE '^[[:space:]]*#')"
  if printf '%s\n' "${rest}" | sed 's/test_pr_tier_scope\.sh//g' | grep -q 'pr_tier_sco'; then
    fs_err "pr_tier_sco... is named outside the '${FS_STEP}' step; never read the tree's copy"
  fi
done

# --- queue-route ----------------------------------------------------------------
# The runner route of pipeline-pr.yml (docs/ci/pipelines.md, "Merge-queue
# runs"). The `changes` job decides `fleet` or `hosted` once, in the step
# RT_STEP, from the classifier's published route and the event; a missing or
# invalid merge-group route fails the step. Every build runner job reads the
# result from `needs.changes.outputs.route` directly, never through `vendor`
# (which runs queued code), so each one lists `changes` in its `needs:`. In
# pipeline-pr.yml (and any workflow that names the classifier):
#   - the `changes` job holds exactly one step named RT_STEP, in exactly the
#     spec form of rt_expected (comment and blank lines aside), right after
#     the fleet-scope step, and exactly one `id: route`;
#   - the `changes` job publishes `route: ${{ steps.route.outputs.route }}`
#     and no other job defines an output named `route`;
#   - in pipeline-pr.yml every job whose runs-on is not a plain hosted label
#     lists `changes` in its `needs:` (compared by exact job name);
#   - in pipeline-pr.yml (which runs on merge groups) only the job `lock-push`
#     may hold a write permission, with exactly the pinned if: that admits
#     only a same-repository pull request or a branch dispatch, and no
#     `id-token` permission appears.
RT_STEP="Decide the runner route"
LOCK_PUSH_IF="    if: \${{ always() && !(github.event_name == 'workflow_dispatch' && github.actor == 'github-actions[bot]') && needs.lock-check.outputs.stale == 'true' && ((github.event_name == 'pull_request' && github.event.pull_request.head.repo.full_name == github.repository) || (github.event_name == 'workflow_dispatch' && github.ref_type == 'branch')) }}"
rt_expected() {
  # shellcheck disable=SC2016  # the text to match carries literal ${...}
  printf '%s\n' \
    "      - name: ${RT_STEP}" \
    '        id: route' \
    '        env:' \
    '          QUEUE_ROUTE: ${{ steps.queue.outputs.route }}' \
    "          FORK_OR_BOT: \${{ github.event_name == 'pull_request' && (github.event.pull_request.head.repo.fork == true || github.actor == 'dependabot[bot]') }}" \
    '        run: |' \
    '          set -euo pipefail' \
    '          case "${GITHUB_EVENT_NAME}" in' \
    '            merge_group)' \
    '              case "${QUEUE_ROUTE}" in fleet|hosted) route="${QUEUE_ROUTE}" ;; *) echo "::error::the merge group has no valid route"; exit 1 ;; esac ;;' \
    '            pull_request)' \
    '              if [ "${FORK_OR_BOT}" = true ]; then route=hosted; else route=fleet; fi ;;' \
    '            push|workflow_dispatch) route=fleet ;;' \
    '            *) echo "::error::event ${GITHUB_EVENT_NAME} has no route"; exit 1 ;;' \
    '          esac' \
    '          echo "route=${route}" >> "$GITHUB_OUTPUT"'
}
# The lock-push job, in full (comment and blank lines aside; action pins
# normalised to @PIN). It runs none of the tree's code: a checkout, an artifact
# download and one step that copies a single regular file and pushes it.
lp_expected() {
  # shellcheck disable=SC2016  # the text to match carries literal ${...}
  printf '%s\n' \
    '  lock-push:' \
    '    name: Commit the regenerated lockfile' \
    '    needs: lock-check' \
    "${LOCK_PUSH_IF}" \
    '    runs-on: ubuntu-24.04' \
    '    timeout-minutes: 10' \
    '    permissions:' \
    '      contents: write' \
    '    steps:' \
    '      - uses: actions/checkout@PIN' \
    '        with:' \
    '          submodules: false' \
    '          ref: ${{ github.event.pull_request.head.sha || github.sha }}' \
    '      - name: Download the regenerated lock' \
    '        uses: actions/download-artifact@PIN' \
    '        with:' \
    '          name: MODULE.bazel.lock' \
    '          path: ${{ runner.temp }}/regenerated-lock' \
    '      - name: Commit regenerated lock to the branch' \
    '        env:' \
    '          HEAD_REF: ${{ github.event.pull_request.head.ref || github.ref_name }}' \
    '        run: |' \
    '          set -euo pipefail' \
    '          new="${RUNNER_TEMP}/regenerated-lock/MODULE.bazel.lock"' \
    '          if [ ! -f "${new}" ] || [ -L "${new}" ]; then' \
    '            echo "::error::the regenerated lock artifact is missing or not a regular file"' \
    '            exit 1' \
    '          fi' \
    '          last_author="$(git log -1 --format=%an)"' \
    '          if [ "${last_author}" = "github-actions[bot]" ]; then' \
    '            echo "::error::the last commit already regenerated the lock and it is still stale; regenerate it locally"' \
    '            exit 1' \
    '          fi' \
    '          rm -f -- MODULE.bazel.lock' \
    '          cp -- "${new}" MODULE.bazel.lock' \
    '          git config user.name "github-actions[bot]"' \
    '          git config user.email "41898282+github-actions[bot]@users.noreply.github.com"' \
    '          git add MODULE.bazel.lock' \
    '          git commit -m "Build: regenerate MODULE.bazel.lock"' \
    '          git push origin "HEAD:refs/heads/${HEAD_REF}"' \
    '          echo "::error::MODULE.bazel.lock was stale; pushed a regenerated lock to ${HEAD_REF}. Re-run CI on the new commit."'
}
rt_err() { err "${wf}: $1 (queue-route)"; }

# job_needs_changes <job-block>: true when its needs: lists `changes`.
# The job name is compared whole (`changes-x` does not count).
job_needs_changes() {
  printf '%s\n' "$1" | awk '
    /^    needs:[[:space:]]*$/ { blk = 1; next }
    blk && /^      - / { v = $0; sub(/^      - /, "", v); gsub(/[ \t\r]|["\047]/, "", v); if (v == "changes") f = 1; next }
    blk { blk = 0 }
    /^    needs:/ {
      v = $0; sub(/^    needs:[ \t]*/, "", v); gsub(/[\[\] \t\r"\047]/, "", v)
      n = split(v, a, ","); for (i = 1; i <= n; i++) if (a[i] == "changes") f = 1
    }
    END { exit f ? 0 : 1 }'
}

for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  qg_mentions="$(grep -E "${QG_PAT}" "${wf}" | grep -vcE '^[[:space:]]*#' || true)"
  if [ "$(basename "${wf}")" != "pipeline-pr.yml" ] && [ "${qg_mentions}" = "0" ]; then
    continue
  fi
  job="$(job_block "${wf}" changes)"
  n_steps="$(printf '%s\n' "${job}" | grep -cxF "      - name: ${RT_STEP}" || true)"
  if [ "${n_steps}" != "1" ]; then
    rt_err "the changes job must hold exactly one step named '${RT_STEP}' (found ${n_steps})"
  else
    sblk="$(printf '%s\n' "${job}" | awk -v n="      - name: ${RT_STEP}" '/^      - / { instep = ($0 == n) } instep { print }' | grep -vE '^[[:space:]]*(#|$)' || true)"
    if [ "${sblk}" != "$(rt_expected)" ]; then
      rt_err "the step '${RT_STEP}' must be in exactly the spec form (no other key, env key or command)"
    fi
    if printf '%s\n' "${job}" | grep -qxF "      - name: ${FS_STEP}"; then
      next_step="$(printf '%s\n' "${job}" | grep -E '^      - ' | awk -v g="      - name: ${FS_STEP}" 'f { print; exit } $0 == g { f = 1 }')"
      if [ "${next_step}" != "      - name: ${RT_STEP}" ]; then
        rt_err "the step '${RT_STEP}' must come right after '${FS_STEP}'"
      fi
    fi
  fi
  if [ "$(printf '%s\n' "${job}" | grep -cE '^        ["'\'']?id["'\'']?:[[:space:]]*["'\'']?route["'\'']?[[:space:]]*$')" != "1" ]; then
    rt_err "the changes job must have exactly one step with id: route"
  fi
  if ! printf '%s\n' "${job}" | grep -qxF "      route: \${{ steps.route.outputs.route }}"; then
    rt_err "the changes job must publish 'route: \${{ steps.route.outputs.route }}'"
  fi
  if [ "$(basename "${wf}")" = "pipeline-pr.yml" ]; then
    # No job that can run on a merge group holds a write token or id-token. The
    # one write job, lock-push, carries the pinned if: that excludes merge
    # groups and forks.
    while IFS=$'\t' read -r wjob wline; do
      [ -n "${wjob}" ] || continue
      if [ "${wjob}" != "lock-push" ]; then
        rt_err "line ${wline}: job '${wjob}' holds a write permission; pipeline-pr.yml runs on merge groups and only lock-push may write"
        continue
      fi
      wif="$(job_block "${wf}" lock-push | grep -E '^    ["'\'']?if["'\'']?[[:space:]]*:' || true)"
      if [ "${wif}" != "${LOCK_PUSH_IF}" ]; then
        rt_err "job 'lock-push' must carry exactly: ${LOCK_PUSH_IF# } (never on a merge group or a fork)"
      fi
      lpblk="$(job_block "${wf}" lock-push | grep -vE '^[[:space:]]*(#|$)' | sed -E 's#(uses: actions/[a-z-]+)@[0-9a-f]{40}.*#\1@PIN#')"
      if [ "${lpblk}" != "$(lp_expected)" ]; then
        rt_err "job 'lock-push' must be exactly its spec text: a checkout, an artifact download and one commit step, running none of the tree's code"
      fi
    done <<EOT
$(write_perm_records "${wf}")
EOT
    if grep -vE '^[[:space:]]*#' "${wf}" | grep -qE 'id-token'; then
      rt_err "id-token permission is forbidden in pipeline-pr.yml"
    fi
    # No other job defines a `route` output; every fleet-capable job needs changes.
    while IFS= read -r oj; do
      [ -n "${oj}" ] || continue
      [ "${oj}" != "changes" ] || continue
      ojb="$(job_block "${wf}" "${oj}")"
      if printf '%s\n' "${ojb}" | grep -qE '^      ["'\'']?route["'\'']?[[:space:]]*:'; then
        rt_err "job '${oj}' defines an output named route; only the changes job decides it"
      fi
      oruns="$(printf '%s\n' "${ojb}" | sed -n -E 's/^    runs-on:[[:space:]]*//p' | head -1)"
      if [ -n "${oruns}" ] && ! is_hosted_label "${oruns}" && ! job_needs_changes "${ojb}"; then
        rt_err "job '${oj}' is routed to the fleet but does not list changes in its needs: (it reads needs.changes.outputs.route)"
      fi
    done <<EOT
$(awk '/^jobs:[[:space:]]*$/ { j = 1; next } j && /^[^[:space:]#]/ { j = 0 } j && /^  [A-Za-z0-9_-]+:[ ]*$/ { k = $1; sub(/:$/, "", k); print k }' "${wf}")
EOT
  fi
done

# --- event-guard --------------------------------------------------------------
# Every workflow other than pipeline-pr.yml that has a fleet runs-on (any
# runs-on that is not a plain hosted label) must carry the hosted job
# `event-guard`, in exactly the form below, and every fleet job must reach it
# through `needs`. A merge_group run takes its caller workflow from the queued
# tree, and the queued tree can also produce push and workflow_dispatch events
# of its own, so the guard checks the event, the ref and the actor: it refuses
# merge-queue refs, any ref outside the pipeline's ALLOWED_REFS, a dispatch
# made with a workflow token and a pull request from a fork or another
# repository. ALLOWED and ALLOWED_REFS are fixed per pipeline (eg_allowed_for,
# eg_refs_for); a file not named there may list only push, schedule and
# workflow_dispatch events and exact refs/heads refs, refs/tags/* and refs/pull/*/merge.
# pipeline-full.yml also allows pull_request (the caller runs it for the
# ci:full label) and schedule (the nightly calls it), and no other event.
# The module release lane and the gates it calls also allow schedule (the
# weekly rehearsal calls the lane); the lane's ref guard refuses a schedule
# that is not a rehearsal (tools/ci/ref_guard.sh).
#   - "Reaches" means a path of needs edges to event-guard along which no job
#     can run after a failed guard. Job keys (if, needs, runs-on,
#     continue-on-error, uses) match quoted or with space before the colon.
#     Before matching, each if: is normalised: quotes stripped, all lines
#     joined (a plain value continues on every line indented more than its
#     key; a #-led line in a block scalar is content), lowercased,
#     whitespace collapsed, and the space between a function name and its (
#     removed.
#   - Relay rule: for every job on a needs path between event-guard and a
#     fleet job (and the fleet jobs themselves, unless rule d pins their if:,
#     that is in a workflow_call file), an if: that contains always(,
#     failure(, cancelled(, ||, ! (a negation anywhere, != included),
#     == false, or success( (unless the whole if: is a bare success()) must
#     be exactly
#       needs.event-guard.result == 'success' && (<inner>)
#     (optionally inside ${{ }}), the parentheses around <inner> one balanced
#     group (string literals ignored) and <inner> free of event-guard, and
#     the job must need event-guard, and a block scalar holding it must strip
#     its final newline (|- or >-). Otherwise the job is rejected by name.
#     Any other if: is accepted as before (GitHub adds success() implicitly
#     unless the expression names a status function).
#   - A pinned fleet job whose if: has always( or failure( does not reach; one
#     whose if: has !cancelled() needs a `needs.<job>.result == 'success'`
#     term for a reaching job. A job with continue-on-error other than false
#     does not pass the guard on to its dependents. The scan covers every
#     workflow file with a fleet runs-on, not a fixed list.
EG_DEFAULT_BRANCH="master"
eg_allowed_for() { # workflow file base name
  case "$1" in
    pipeline-full.yml) printf '%s' "push workflow_dispatch pull_request schedule" ;;
    pipeline-nightly.yml) printf '%s' "schedule workflow_dispatch" ;;
    pipeline-tidy-sweep.yml) printf '%s' "workflow_dispatch" ;;
    gate-*.yml|pipeline-release-*.yml) printf '%s' "push workflow_dispatch schedule" ;;
    nginx-org-rebuild.yml) printf '%s' "workflow_dispatch" ;;
    *) printf '%s' "" ;;
  esac
}
eg_refs_for() { # workflow file base name
  case "$1" in
    pipeline-full.yml) printf '%s' "refs/heads/${EG_DEFAULT_BRANCH} refs/heads/ci-dev refs/pull/*/merge" ;;
    pipeline-nightly.yml|pipeline-tidy-sweep.yml) printf '%s' "refs/heads/${EG_DEFAULT_BRANCH}" ;;
    gate-*.yml|pipeline-release-*.yml) printf '%s' "refs/tags/* refs/heads/${EG_DEFAULT_BRANCH}" ;;
    # The nginx.org lane: a dispatch on master only, never on a tag (rule
    # release-env reads this entry; the lane has no fleet job).
    nginx-org-rebuild.yml) printf '%s' "refs/heads/${EG_DEFAULT_BRANCH}" ;;
    *) printf '%s' "" ;;
  esac
}

# Expected text of the event-guard job for an ALLOWED and an ALLOWED_REFS value.
eg_expected() {
  # shellcheck disable=SC2016  # the text to match carries literal ${{ ... }}
  printf '%s\n' \
    '  event-guard:' \
    '    name: Event guard (refuses merge_group, unexpected events, refs and actors)' \
    '    runs-on: ubuntu-24.04' \
    '    steps:' \
    '      - name: Refuse events, refs and actors this pipeline must never run on' \
    '        env:' \
    '          EVENT: ${{ github.event_name }}' \
    '          REF: ${{ github.ref }}' \
    '          ACTOR: ${{ github.actor }}' \
    '          PR_FORK: ${{ github.event.pull_request.head.repo.fork }}' \
    '          PR_HEAD_REPO: ${{ github.event.pull_request.head.repo.full_name }}' \
    '          REPOSITORY: ${{ github.repository }}' \
    "          ALLOWED: \"$1\"" \
    "          ALLOWED_REFS: \"$2\"" \
    '        run: |' \
    '          set -euo pipefail' \
    '          set -f' \
    '          case " ${ALLOWED} " in *" ${EVENT} "*) ;; *) echo "::error::event ${EVENT} is not allowed in this pipeline"; exit 1;; esac' \
    '          case "${REF}" in refs/heads/gh-readonly-queue/*) echo "::error::merge queue refs never run this pipeline"; exit 1;; esac' \
    '          ok=no' \
    '          # shellcheck disable=SC2254  # the allowed refs are globs on purpose' \
    '          for r in ${ALLOWED_REFS}; do case "${REF}" in ${r}) ok=yes;; esac; done' \
    '          [ "${ok}" = yes ] || { echo "::error::ref ${REF} is not allowed in this pipeline"; exit 1; }' \
    '          if [ "${EVENT}" = workflow_dispatch ] && [ "${ACTOR}" = "github-actions[bot]" ]; then echo "::error::dispatches made with a workflow token are not allowed"; exit 1; fi' \
    '          if [ "${EVENT}" = pull_request ] && { [ "${PR_FORK}" = true ] || [ "${PR_HEAD_REPO}" != "${REPOSITORY}" ]; }; then echo "::error::pull requests from forks are not allowed in this pipeline"; exit 1; fi' \
    '          echo "event ${EVENT} on ${REF} accepted"'
}

# Fleet jobs that do not reach event-guard, one per line (see the rules above).
eg_unreached() { # workflow file, 1 if it is a workflow_call file (rule d pins its fleet jobs)
  awk -v hosted="${HOSTED_LABELS}" -v wcall="$2" '
    BEGIN { n = split(hosted, h, " "); for (i = 1; i <= n; i++) ishosted[h[i]] = 1 }
    # The parenthesised guard conjunct: exactly
    # needs.event-guard.result == \047success\047 && (<inner>), the parentheses
    # around <inner> one balanced group (string literals ignored) and <inner>
    # free of event-guard.
    function guardform(t,   p, inner, q, d, c, i) {
      if (t ~ /^\$\{\{/) { if (t !~ /\}\}$/) return 0; sub(/^\$\{\{ ?/, "", t); sub(/ ?\}\}$/, "", t) }
      if (index(t, "${{") || index(t, "}}")) return 0
      p = "needs.event-guard.result == \047success\047 && ("
      if (index(t, p) != 1 || substr(t, length(t), 1) != ")") return 0
      inner = substr(t, length(p) + 1, length(t) - length(p) - 1)
      if (index(inner, "event-guard")) return 0
      q = inner; gsub(/\047[^\047]*\047/, "", q)
      if (index(q, "\047")) return 0
      d = 0
      for (i = 1; i <= length(q); i++) {
        c = substr(q, i, 1)
        if (c == "(") d++
        else if (c == ")") { d--; if (d < 0) return 0 }
      }
      return d == 0
    }
    # An if: value continues on every following line indented more than its
    # key (column 4), a #-led line included (block scalar content).
    injobs && inif {
      if ($0 ~ /^     / || $0 ~ /^[[:space:]]*$/) { v = $0; gsub(/^[[:space:]]+/, "", v); iff[job] = iff[job] " " v; next }
      inif = 0
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs = 1; next }
    injobs && /^[^[:space:]#]/ { injobs = 0 }
    injobs && /^  [^[:space:]]/ {
      job = $0; sub(/^  /, "", job); sub(/[ \t]*:.*$/, "", job); gsub(/["\047]/, "", job)
      order[++nj] = job; inneeds = 0; next
    }
    injobs && /^    ["\047]?needs["\047]?[ \t]*:/ {
      v = $0; sub(/^    [^:]+:[[:space:]]*/, "", v); gsub(/[\[\],]/, " ", v)
      needs[job] = v; inneeds = (v ~ /^[[:space:]]*$/); next
    }
    injobs && inneeds && /^      - / { v = $0; sub(/^      - /, "", v); needs[job] = needs[job] " " v; next }
    injobs && /^    ["\047]?[A-Za-z_-]+["\047]?[ \t]*:/ {
      inneeds = 0
      k = $0; sub(/^    /, "", k); sub(/[ \t]*:.*$/, "", k); gsub(/["\047]/, "", k); v = $0; sub(/^    [^:]+:[[:space:]]*/, "", v)
      if (k == "if") { iff[job] = v; blk[job] = ""; if (v ~ /^[>|][-+0-9]*[[:space:]]*$/) { iff[job] = ""; blk[job] = v }; inif = 1 }
      else if (k == "continue-on-error") { gsub(/["\047]/, "", v); coe[job] = tolower(v) }
      else if (k == "runs-on") ro[job] = v
    }
    END {
      for (i = 1; i <= nj; i++) reach[order[i]] = 0
      changed = 1
      while (changed) {
        changed = 0
        for (i = 1; i <= nj; i++) {
          j = order[i]
          if (reach[j]) continue
          t = tolower(iff[j]); gsub(/[[:space:]]+/, " ", t); sub(/^ /, "", t); sub(/ $/, "", t)
          if (t ~ /^".*"$/ || t ~ /^\047.*\047$/) t = substr(t, 2, length(t) - 2)
          while (match(t, /[a-z0-9_] \(/)) t = substr(t, 1, RSTART) substr(t, RSTART + 2)
          u = t; gsub(/ /, "", u)
          # An explicit success() turns off the implicit one as well; only a
          # bare success() equals the default.
          w = u; sub(/^\$\{\{/, "", w); sub(/\}\}$/, "", w)
          risky = (u ~ /always\(|failure\(|cancelled\(|\|\||!|==false/ || (u ~ /success\(/ && w != "success()"))
          m = split(needs[j], nd, " "); ok = 0
          hasg = 0
          for (x = 1; x <= m; x++) if (nd[x] == "event-guard") hasg = 1
          fleet = (ro[j] != "" && !(ro[j] in ishosted))
          pinned = (fleet && wcall == 1)
          # A block scalar without strip chomping (|, >, |+, >+) keeps a final
          # newline: text around ${{ }}, which GitHub reads as a non-empty string.
          kept = (blk[j] != "" && blk[j] !~ /-/ && index(t, "${{"))
          if (!pinned && risky) { ok = (hasg && !kept && guardform(t)); if (!ok) badform[j] = 1 }
          else if (t ~ /always\(|failure\(/) ok = 0
          else {
            for (x = 1; x <= m; x++) {
              d = nd[x]
              if (d != "event-guard" && (!(d in reach) || !reach[d])) continue
              if (coe[d] != "" && coe[d] != "false") continue
              if (t ~ /cancelled\(\)/ && index(t, tolower("needs." d ".result == \047success\047")) == 0) continue
              ok = 1; break
            }
          }
          if (ok) { reach[j] = 1; changed = 1 }
        }
      }
      # Jobs below event-guard (a needs path up to it).
      changed = 1
      while (changed) {
        changed = 0
        for (i = 1; i <= nj; i++) {
          j = order[i]
          if (below[j]) continue
          m = split(needs[j], nd, " ")
          for (x = 1; x <= m; x++) if (nd[x] == "event-guard" || below[nd[x]]) { below[j] = 1; changed = 1; break }
        }
      }
      # Unreached fleet jobs ("F <job>"), and every job on a needs path between
      # event-guard and a fleet job whose if: breaks the parenthesised guard
      # rule ("R <job>").
      for (i = 1; i <= nj; i++) {
        j = order[i]
        if (j == "event-guard" || ro[j] == "" || (ro[j] in ishosted)) continue
        if (!reach[j]) print "F " j
        sp = 0; stk[++sp] = j
        while (sp > 0) {
          a = stk[sp--]
          if (a in seen) continue
          seen[a] = 1
          if (badform[a] && below[a]) print "R " a
          m = split(needs[a], nd, " ")
          for (x = 1; x <= m; x++) if (nd[x] != "event-guard") stk[++sp] = nd[x]
        }
      }
    }
  ' "$1"
}


# --- release-env, the nginx.org lane ----------------------------------------
# nginx-org-rebuild.yml is dispatched on master and names the module release
# in its module_tag input, so the `release` environment admits master for it.
# What keeps a master run from signing anything it should not is pinned here.
# All its jobs are hosted, so the fleet event-guard form above does not apply;
# the lane's own guard is checked instead (rule release-env):
#   - on: is workflow_dispatch alone, and it has a module_tag input;
#   - the event-guard job is exactly the text of nginxorg_eg_expected (comment
#     and blank lines aside): one step, no if: or continue-on-error at job or
#     step level, ALLOWED_REFS from the ref table (eg_refs_for
#     nginx-org-rebuild.yml: exact refs/heads refs, no glob, no tag), and the
#     script that refuses another event, an app or bot actor, another ref and
#     a module_tag outside ^module-v[0-9]+\.[0-9]+\.[0-9]+$;
#   - plan needs event-guard and has no if: or continue-on-error; every other
#     job needs plan;
#   - each job with `environment: release` has a one-line if: of the form
#     ${{ !cancelled() && <term> && ... }}, each term being
#     needs.<job>.result == 'success' or needs.plan.outputs.dry_run == 'false'
#     (which must be one of them), and nothing else: no ||, no other status
#     function;
#   - inputs.module_tag appears only as a step env value
#     (`MODULE_TAG: ${{ inputs.module_tag }}`), never in a run: block, and
#     github.ref_name appears nowhere (the release is module_tag, not the
#     run's ref);
#   - every checkout ref: is ${{ github.sha }}, so the plan, the approval and
#     the signing jobs run the one commit the dispatch was made at.
nginxorg_eg_expected() { # ALLOWED_REFS value
  # shellcheck disable=SC2016  # the text to match carries literal ${{ ... }} and $VAR
  printf '%s\n' \
    '  event-guard:' \
    '    name: Event guard' \
    '    runs-on: ubuntu-24.04' \
    '    timeout-minutes: 5' \
    '    steps:' \
    "      - name: A person's dispatch on master for a module release tag" \
    '        env:' \
    '          EVENT: ${{ github.event_name }}' \
    '          REF: ${{ github.ref }}' \
    '          ACTOR: ${{ github.actor }}' \
    '          TRIGGERING_ACTOR: ${{ github.triggering_actor }}' \
    '          MODULE_TAG: ${{ inputs.module_tag }}' \
    "          ALLOWED_REFS: \"$1\"" \
    '        run: |' \
    '          set -euo pipefail' \
    '          [ "$EVENT" = workflow_dispatch ] || { echo "::error::only a dispatch runs this lane"; exit 1; }' \
    '          for a in "$ACTOR" "$TRIGGERING_ACTOR"; do' \
    '            case "$a" in *"[bot]") echo "::error::a dispatch or re-run by an app or bot account ($a) is not allowed"; exit 1 ;; esac' \
    '          done' \
    '          [ "$REF" = "$ALLOWED_REFS" ] || { echo "::error::dispatch this lane on master (--ref master -f module_tag=module-vX.Y.Z), not on '"'"'$REF'"'"'"; exit 1; }' \
    '          [[ "$MODULE_TAG" =~ ^module-v[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "::error::module_tag must be module-vX.Y.Z"; exit 1; }' \
    '          echo "dispatch on ${REF} for ${MODULE_TAG} by ${ACTOR} accepted"'
}
# Jobs with environment: release whose if: is not the pinned form, one per
# line: "<job> <tab> <line> <tab> <if: text or -none->".
nginxorg_env_if_records() {
  awk -v tab="${TAB}" '
    function ok(c,   t, n, i, dry) {
      if (c !~ /^\$\{\{ .* \}\}$/) return 0
      c = substr(c, 5, length(c) - 7)
      n = split(c, t, / && /)
      if (t[1] != "!cancelled()") return 0
      dry = 0
      for (i = 2; i <= n; i++) {
        if (t[i] == "needs.plan.outputs.dry_run == \047false\047") { dry = 1; continue }
        if (t[i] !~ /^needs\.[A-Za-z0-9_-]+\.result == \047success\047$/) return 0
      }
      return dry
    }
    function flush() { if (job != "" && env_line > 0 && !ok(cond)) printf "%s%s%d%s%s\n", job, tab, env_line, tab, (cond == "" ? "-none-" : cond) }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { flush(); injobs=0; job="" }
    injobs && /^  [^[:space:]]/ { flush(); job=$1; sub(/:$/, "", job); env_line=0; cond=""; next }
    injobs && /^    environment:[[:space:]]*["\047]?release["\047]?[[:space:]]*$/ { env_line=NR }
    injobs && /^    ["\047]?if["\047]?[[:space:]]*:/ { cond=$0; sub(/^[^:]*:[[:space:]]*/, "", cond); sub(/[[:space:]]+$/, "", cond) }
    END { flush() }
  ' "$1"
}
for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  [ "$(basename "${wf}")" = "nginx-org-rebuild.yml" ] || continue
  ng_refs="$(eg_refs_for nginx-org-rebuild.yml)"
  ng_err() { err "${wf}: $* (rule release-env)"; }
  [ "$(on_triggers "${wf}" | tr '\n' ' ')" = "workflow_dispatch " ] || ng_err "on: must be workflow_dispatch alone"
  grep -qE '^      module_tag:[[:space:]]*$' "${wf}" || ng_err "the dispatch needs a module_tag input"
  case "${ng_refs}" in *[*?[]*|*refs/tags/*|"") ng_err "ALLOWED_REFS of the lane must be exact refs/heads refs" ;; esac
  # The job's text, comment lines, blank lines and the runner pin note aside.
  ng_eg="$(awk '/^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($1 == "event-guard:") } /^[^[:space:]#]/ { inj = 0 } inj && !/^[[:space:]]*#/ && !/^[[:space:]]*$/ { print }' "${wf}")"
  if [ -z "${ng_eg}" ]; then
    ng_err "the lane needs the job 'event-guard'"
  elif [ "${ng_eg}" != "$(nginxorg_eg_expected "${ng_refs}")" ]; then
    ng_err "the event-guard job must match its pinned text exactly (nginxorg_eg_expected): one step, no if: or continue-on-error, no other line"
  fi
  ng_jobs="$(job_records "${wf}")"
  if printf '%s\n' "${ng_jobs}" | awk -F"${TAB}" '$1=="KEY" && $2=="plan" && ($3=="if" || $3=="continue-on-error") {f=1} END {exit !f}'; then
    ng_err "the plan job takes no if: or continue-on-error: it runs only after a passed event guard"
  fi
  while IFS="${TAB}" read -r ng_kind ng_job _; do
    [ "${ng_kind}" = JOB ] || continue
    [ "${ng_job}" != event-guard ] || continue
    ng_needs="$(printf '%s\n' "${ng_jobs}" | awk -F"${TAB}" -v j="${ng_job}" '$1=="KEY" && $2==j && $3=="needs" {print $5}' | tr -d '[],' )"
    ng_want=plan
    [ "${ng_job}" != plan ] || ng_want=event-guard
    case " ${ng_needs} " in *" ${ng_want} "*) ;; *) ng_err "job '${ng_job}' must need ${ng_want}" ;; esac
  done <<EOT
${ng_jobs}
EOT
  while IFS="${TAB}" read -r ng_job ng_l ng_c; do
    [ -n "${ng_job}" ] || continue
    err "${wf}:${ng_l}: job '${ng_job}' names environment release but its if: is not \${{ !cancelled() && <needs.<job>.result == 'success' terms> && needs.plan.outputs.dry_run == 'false' }} (got ${ng_c}) (rule release-env)"
  done <<EOT
$(nginxorg_env_if_records "${wf}")
EOT
  ng_bad="$(grep -nE 'github\.ref_name' "${wf}" | grep -vE '^[0-9]+:[[:space:]]*#' || true)"
  [ -z "${ng_bad}" ] || ng_err "github.ref_name is used; the module release is the validated module_tag: ${ng_bad}"
  ng_bad="$(grep -nE 'inputs\.module_tag' "${wf}" | grep -vE '^[0-9]+:[[:space:]]*#' | grep -vE '^[0-9]+:          MODULE_TAG: \$\{\{ inputs\.module_tag \}\}$' || true)"
  [ -z "${ng_bad}" ] || ng_err "inputs.module_tag may appear only as a step's 'MODULE_TAG: \${{ inputs.module_tag }}': ${ng_bad}"
  ng_bad="$(grep -nE '^[[:space:]]+ref:' "${wf}" | grep -vE '^[0-9]+:[[:space:]]+ref: \$\{\{ github\.sha \}\}$' || true)"
  [ -z "${ng_bad}" ] || ng_err "every checkout ref: must be \${{ github.sha }}: ${ng_bad}"
done

for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  base="$(basename "${wf}")"
  [ "${base}" != "pipeline-pr.yml" ] || continue
  # Any runs-on that is not a plain hosted label is a fleet job.
  fleet_jobs="$(job_records "${wf}" | awk -F"${TAB}" '$1=="KEY" && $3=="runs-on" {print $2 "\t" $5}' | while IFS="${TAB}" read -r j v; do
    if [ -n "${v}" ] && ! is_hosted_label "${v}"; then printf '%s\n' "${j}"; fi
  done)"
  [ -n "${fleet_jobs}" ] || continue
  eg_block="$(awk '/^(  )?#/ { next } /^    # pinned to 24\.04: / { next } /^  [A-Za-z0-9_-]+:[ ]*$/ { inj = ($1 == "event-guard:") } /^[^[:space:]]/ { inj = 0 } inj { print }' "${wf}")"
  if [ -z "${eg_block}" ]; then
    err "${wf}: a fleet pipeline needs the hosted job 'event-guard' (event-guard)"
    continue
  fi
  eg_allowed="$(eg_allowed_for "${base}")"
  eg_refs="$(eg_refs_for "${base}")"
  eg_val="$(printf '%s\n' "${eg_block}" | sed -n 's/^          ALLOWED: "\([^"]*\)"$/\1/p')"
  eg_rval="$(printf '%s\n' "${eg_block}" | sed -n 's/^          ALLOWED_REFS: "\([^"]*\)"$/\1/p')"
  set -f
  if [ -n "${eg_allowed}" ]; then
    [ "${eg_val}" = "${eg_allowed}" ] || err "${wf}: the event-guard ALLOWED list must be exactly '${eg_allowed}' (event-guard)"
    [ "${eg_rval}" = "${eg_refs}" ] || err "${wf}: the event-guard ALLOWED_REFS list must be exactly '${eg_refs}' (event-guard)"
  else
    for t in ${eg_val}; do
      case "${t}" in push|schedule|workflow_dispatch) ;; *) err "${wf}: event '${t}' may not be allowed by the event-guard (event-guard)" ;; esac
    done
    for t in ${eg_rval}; do
      case "${t}" in refs/heads/gh-readonly-queue/*|refs/heads/*[*?[]*) err "${wf}: ref '${t}' may not be allowed by the event-guard (event-guard)" ;; refs/heads/*|"refs/tags/*"|"refs/pull/*/merge") ;; *) err "${wf}: ref '${t}' may not be allowed by the event-guard (event-guard)" ;; esac
    done
  fi
  set +f
  if [ -z "${eg_val}" ] || [ -z "${eg_rval}" ] || [ "${eg_block}" != "$(eg_expected "${eg_val}" "${eg_rval}")" ]; then
    err "${wf}: the event-guard job must match the spec form exactly: no other key, step or command (event-guard)"
  fi
  while read -r ukind uj; do
    [ -n "${uj}" ] || continue
    if [ "${ukind}" = R ]; then
      err "${wf}: job '${uj}' has an if: with always(, failure(, cancelled(, ||, ! or == false that is not exactly needs.event-guard.result == 'success' && (<inner>) (event-guard)"
    else
      err "${wf}: fleet job '${uj}' does not reach event-guard through needs, or could run after it failed (event-guard)"
    fi
  done <<EOT
$(eg_unreached "${wf}" "$(on_triggers "${wf}" | grep -qx workflow_call && echo 1 || echo 0)")
EOT
done

# --- (verify-parity) TOOLCHAIN_IMAGE_VERIFY mirrors the job's own runs-on ------
# A job that sets TOOLCHAIN_IMAGE_VERIFY (job-level env) to an expression must
# use the SAME condition as its runs-on: `required` when runs-on picks the
# hosted label, `auto` only when it picks the build-runner label. The text is
# repeated in two places, so a drift could turn `required` into `auto` on a
# hosted run. A literal `required` is always fine; a literal `auto` is a
# failure on a job whose runs-on can pick a hosted label.
verify_records() { # file -> job, runs-on, verify, envform, stepver, toolchain, mixed (tab-separated)
  awk -v tab="${TAB}" '
    function endjob() {
      if (job == "") return
      n++; names[n] = job; RO[n] = ro; VER[n] = ver; EF[n] = envform; SV[n] = stepver
      TC[n] = tcname ? 1 : 0; AL[n] = alias; ANC[n] = anchor
      job = ""
    }
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { endjob(); injobs=0 }
    injobs && /^  [^[:space:]]/ {
      endjob(); job=$0; sub(/^  /, "", job); sub(/[ \t]*:.*$/, "", job); gsub(/["\047]/, "", job)
      ro=""; ver=""; envform=""; stepver=0; inenv=0; tcname=0; alias=""; anchor=""; next
    }
    !injobs || job == "" { next }
    /^    runs-on:/ { v=$0; sub(/^    runs-on:[[:space:]]*/, "", v); ro=v; inenv=0; next }
    /^    env:/ {
      v=$0; sub(/^    env:[[:space:]]*/, "", v)
      sub(/^&[^[:space:]]+[[:space:]]*/, "", v)   # an anchor on a plain block is still a plain block
      envform = (v == "") ? "plain" : "other"; inenv=(v == ""); next
    }
    /^    steps:[[:space:]]*&/ { v=$0; sub(/^.*&/, "", v); sub(/[[:space:]].*$/, "", v); anchor=v }
    /^    steps:[[:space:]]*\*/ { v=$0; sub(/^.*\*/, "", v); sub(/[[:space:]].*$/, "", v); alias=v }
    /^    [^[:space:]]/ { inenv=0 }
    /TOOLCHAIN_IMAGE_VERIFY/ {
      if (inenv && $0 ~ /^      TOOLCHAIN_IMAGE_VERIFY:/) { v=$0; sub(/^      TOOLCHAIN_IMAGE_VERIFY:[[:space:]]*/, "", v); sub(/[[:space:]]+$/, "", v); ver=v }
      else stepver=1
    }
    # Any mention of the toolchain-using scripts, in any formatting; over-matching fails closed.
    /release_nginx|release_sidecar|toolchain_image/ { tcname=1 }
    END {
      endjob()
      for (i = 1; i <= n; i++) if (ANC[i] != "" && TC[i]) anchortc[ANC[i]] = 1
      for (i = 1; i <= n; i++) {
        tc = TC[i] || (AL[i] != "" && (AL[i] in anchortc))
        mixed = (RO[i] ~ /\047(ubuntu|windows|macos)-/ && RO[i] ~ /\047fleet-/) ? 1 : 0
        printf "%s%s%s%s%s%s%s%s%s%s%s%s%d\n", names[i], tab, (RO[i] == "" ? "-" : RO[i]), tab, (VER[i] == "" ? "-" : VER[i]), tab, (EF[i] == "" ? "-" : EF[i]), tab, SV[i], tab, (tc ? 1 : 0), tab, mixed
      }
    }
  ' "$1"
}

mixed_toolchain_jobs=0
verify_wf_seen=""
for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  wf_mixed=0
  while IFS="${TAB}" read -r vj vro vver vef vsv vtc vmixed; do
    [ -n "${vj}" ] || continue
    # An empty field is "-" (tab is IFS whitespace, so empties would collapse).
    [ "${vro}" != "-" ] || vro=""
    [ "${vver}" != "-" ] || vver=""
    if [ "${vtc}" = 1 ]; then
      # Fail closed on forms this parser cannot follow, in a toolchain-build job.
      if [ "${vef}" = other ]; then
        err "${wf}: job '${vj}': unsupported form (an aliased or flow-style env), set TOOLCHAIN_IMAGE_VERIFY as a plain job-level env key (verify-parity)"
        continue
      fi
      if [ "${vsv}" = 1 ]; then
        err "${wf}: job '${vj}': unsupported form (TOOLCHAIN_IMAGE_VERIFY outside the job-level env block), set TOOLCHAIN_IMAGE_VERIFY as a plain job-level env key (verify-parity)"
        continue
      fi
      if [ "${vmixed}" = 1 ]; then
        wf_mixed=$((wf_mixed + 1))
        if [ -z "${vver}" ]; then
          err "${wf}: job '${vj}' can run on a hosted label or the build runner and builds with a toolchain image, but sets no TOOLCHAIN_IMAGE_VERIFY (it would default to auto on a hosted run) (verify-parity)"
          continue
        fi
      fi
    fi
    [ -n "${vver}" ] || continue
    vver="${vver%\"}"; vver="${vver#\"}"; vver="${vver%\'}"; vver="${vver#\'}"
    case "${vver}" in
      required) continue ;;
      auto)
        case "${vro}" in
          *"'ubuntu-"*|*"'windows-"*|*"'macos-"*) err "${wf}: job '${vj}' sets TOOLCHAIN_IMAGE_VERIFY to a literal auto but its runs-on can pick a hosted label; use the runs-on condition ('required' on the hosted side) (verify-parity)" ;;
          *'${{'*) ;;
          *) if is_hosted_label "${vro}"; then err "${wf}: job '${vj}' sets TOOLCHAIN_IMAGE_VERIFY to a literal auto on a hosted runs-on (verify-parity)"; fi ;;
        esac
        continue ;;
    esac
    # An expression: ${{ <cond> && 'required' || 'auto' }} beside
    # runs-on: ${{ <cond> && '<hosted>' || '<build-runner>' }}.
    vcond="${vver#\$\{\{ }"; vcond="${vcond% \}\}}"
    rcond="${vro#\$\{\{ }"; rcond="${rcond% \}\}}"
    if [ "${vcond}" = "${vver}" ] || [ "${vcond%" && 'required' || 'auto'"}" = "${vcond}" ]; then
      err "${wf}: job '${vj}': TOOLCHAIN_IMAGE_VERIFY must be a literal required, or \${{ <runs-on condition> && 'required' || 'auto' }} (verify-parity)"
      continue
    fi
    vcond="${vcond%" && 'required' || 'auto'"}"
    if [ "${rcond}" = "${vro}" ] || ! printf '%s' "${rcond}" | grep -qE " && '[^']+' \|\| '[^']+'$"; then
      err "${wf}: job '${vj}': TOOLCHAIN_IMAGE_VERIFY is an expression but runs-on is not a '<cond> && <hosted> || <runner>' expression (verify-parity)"
      continue
    fi
    # Orientation: required is the TRUE branch of the verify expression, so the
    # TRUE branch of runs-on must be the hosted label and the FALSE branch the
    # build-runner (fleet) label; a swapped runs-on would give auto on hosted runs.
    if [[ "${rcond}" =~ \ \&\&\ \'([^\']+)\'\ \|\|\ \'([^\']+)\'$ ]]; then
      case "${BASH_REMATCH[1]}" in ubuntu-*|windows-*|macos-*) ;; *) err "${wf}: job '${vj}': the TRUE branch of runs-on ('${BASH_REMATCH[1]}') must be a hosted label to mirror TOOLCHAIN_IMAGE_VERIFY ('required' first) (verify-parity)"; continue ;; esac
      case "${BASH_REMATCH[2]}" in fleet-*) ;; *) err "${wf}: job '${vj}': the FALSE branch of runs-on ('${BASH_REMATCH[2]}') must be the build-runner label to mirror TOOLCHAIN_IMAGE_VERIFY ('auto' last) (verify-parity)"; continue ;; esac
    fi
    rcond="$(printf '%s' "${rcond}" | sed -E "s/ && '[^']+' \|\| '[^']+'\$//")"
    if [ "${vcond}" != "${rcond}" ]; then
      err "${wf}: job '${vj}': the TOOLCHAIN_IMAGE_VERIFY condition drifted from the job's runs-on condition (verify-parity)
  runs-on: ${rcond}
  verify:  ${vcond}"
    fi
  done <<EOT
$(verify_records "${wf}")
EOT
  # Sanity: the two real pipelines each carry a mixed toolchain-build job; a
  # parse that finds none has lost them.
  # Only the real tree (it has the release script); fixture trees reuse the names.
  case "$([ -f tools/ci/release_nginx.sh ] && basename "${wf}")" in
    pipeline-release-module.yml|pipeline-full.yml)
      [ "${wf_mixed}" -ge 1 ] || err "${wf}: found no mixed toolchain-build job (parser lost them, or the job moved); the verify-parity rule needs at least one here (verify-parity)" ;;
  esac
done

# --- (e) topology token scan --------------------------------------------------
SCAN_DIRS=()
[ -d .github ] && SCAN_DIRS+=(.github)
[ -d tools/ci ] && SCAN_DIRS+=(tools/ci)

scan_hits() { # pattern [dir...]  (default: every scan dir)
  local pat="$1" dirs
  shift
  if [ $# -gt 0 ]; then dirs=("$@"); else dirs=(${SCAN_DIRS[@]+"${SCAN_DIRS[@]}"}); fi
  [ ${#dirs[@]} -gt 0 ] || return 0
  grep -rInE -I "${pat}" "${dirs[@]}" 2>/dev/null \
    | grep -v '^\.github/hygiene-rules\.txt:' \
    | grep -v '^\.github/hygiene-hashed-tokens\.txt:' \
    | grep -v '^tools/ci/check-workflow-shape\.sh:' \
    | grep -v '^tools/ci/testdata/workflow-shape/' \
    || true
}

check_token() { # description, pattern [dir...]
  local hits desc="$1" pat="$2"
  shift 2
  hits="$(scan_hits "${pat}" "$@")"
  if [ -n "${hits}" ]; then
    err "topology token scan: ${desc} (rule e):
${hits}"
  fi
}

check_token "LAN (RFC1918) IP literal" '\b(10\.[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}|172\.(1[6-9]|2[0-9]|3[01])\.[0-9]{1,3}\.[0-9]{1,3}|192\.168\.[0-9]{1,3}\.[0-9]{1,3})\b'
check_token "'.home' host suffix" '\.home([^A-Za-z0-9]|$)'
check_token "remote-cache port ':9090'" ':9090'
check_token "'self-hosted'" '\bself-hosted\b'
# The compound label is split across two quoted strings so that this file
# itself stays clean under the public-tree hygiene gate's label rule.
# The full word list applies to .github/, where runner labels live. Under
# tools/ci the bare word "pool" is dropped: IIS application pools are a
# product concept the Windows scripts name all the time, and a label can only
# take effect through a workflow file.
if [ -d .github ]; then
  check_token "retired runner label word" '\b(dedicated|pool|linux-x64-''pool|real-linux|macos-native|mac-linux|auxiliary|highmem|farm-controller|tr-host)\b' .github
fi
if [ -d tools/ci ]; then
  check_token "retired runner label word" '\b(dedicated|linux-x64-''pool|real-linux|macos-native|mac-linux|auxiliary|highmem|farm-controller|tr-host)\b' tools/ci
fi

# --- (cache-auth) the cache alias travels with the credentials mount ---------
CA_DIRS=()
[ -d .github ] && CA_DIRS+=(.github)
[ -d tools ] && CA_DIRS+=(tools)
if [ ${#CA_DIRS[@]} -gt 0 ]; then
  ca_hits="$(grep -rInE -I 'add-host[= ]+["'\'']?bazel-remote-cache' "${CA_DIRS[@]}" 2>/dev/null \
    | grep -v '^tools/ci/remote-cache-docker-args\.sh:' \
    | grep -v '^tools/ci/test_remote_cache_docker_args\.sh:' \
    | grep -v '^tools/ci/check-workflow-shape\.sh:' \
    | grep -v '^tools/ci/testdata/workflow-shape/' \
    | grep -v '# predates remote-cache-docker-args\.sh$' \
    || true)"
  if [ -n "${ca_hits}" ]; then
    err "the remote cache alias is mapped without tools/ci/remote-cache-docker-args.sh (cache-auth):
${ca_hits}"
  fi
fi

# --- (release-cache) release packages are built without the shared cache ----
# Comment lines are skipped and backslash continuations are joined, so a flag
# may sit on a later line of the same command.
RELEASE_BUILD_FILES=(
  .github/workflows/pipeline-release-module.yml
  .github/workflows/nginx-org-rebuild.yml
  tools/vendor-deps.sh
  tools/ci/release_nginx.sh
  tools/ci/release_ea4_build.sh
  install/nginx/build_module_in_container.sh
  install/rpm/build_apache_el8_in_container.sh
  install/rpm/build_apache_el10_in_container.sh
)
release_cache_hits() { # file -> line: reason
  awk '
    # The value behind a name in l, up to a quote, blank, ")" or ",".
    function value(l, name,    v) {
      if (!index(l, name)) return ""
      v = substr(l, index(l, name) + length(name)); sub(/^["\047]/, "", v)
      if (match(v, /["\047 ),]/)) v = substr(v, 1, RSTART - 1)
      return v
    }
    # Directories: release-only ones.
    function own(l, at,    t, v) {
      t = l
      gsub(/\$\{HOME\}|\$HOME/, "~", t)
      while (FILENAME !~ /vendor-deps\.sh$/ && match(t, /~\/\.cache\/[A-Za-z0-9_.-]*/)) {
        v = substr(t, RSTART + 9, RLENGTH - 9); t = substr(t, RSTART + RLENGTH)
        if (v !~ /^(mps-release-)/) print at ": a cache directory that is not release-only (~/.cache/" v ")"
      }
      t = l
      while (match(t, /-v +"?[^" ]*"?:\/(cache|tmp\/bazel-out)/)) {
        v = substr(t, RSTART, RLENGTH); t = substr(t, RSTART + RLENGTH)
        sub(/^-v +"?/, "", v); sub(/"?:\/(cache|tmp\/bazel-out)$/, "", v)
        if (v !~ /^(\$\{BAZEL_CACHE_DIR\}|\$\{CACHE_ROOT\}|\$cache_dir|\$PWD\/\.ci-cache\/bazel-out)$/)
          print at ": mounts a cache directory that is not release-only (" v ")"
      }
      if (l ~ /CACHE_ROOT=/ && l !~ /CACHE_ROOT="\$\{HOME\}\/\.cache\/mps-release-/)
        print at ": CACHE_ROOT is not release-only"
      if (l ~ /CACHE_DIR=/ && l !~ /CACHE_DIR="?\$\{(CACHE_ROOT\}|RUNNER_TEMP\}\/)/)
        print at ": CACHE_DIR is not release-only"
      if (l ~ /--disk_cache=/) {
        v = value(l, "--disk_cache=")
        if (v != "/cache" && v != "$diskCache" && v != "${BAZEL_DISK_CACHE}" && v != "C:/bazel-disk")
          print at ": --disk_cache is not release-only (" v ")"
      }
      if (l ~ /--output_user_root=/) {
        v = value(l, "--output_user_root=")
        if (v != "/tmp/bazel-out" && v != "$outRoot" && v != "$($env:WIN_BAZEL_OUTPUT_ROOT")
          print at ": --output_user_root is not release-only (" v ")"
      }
      if (l ~ /\$(outRoot|releaseRoot) *= / && l !~ /\+ \047\/r\047[ \t]*$/ && l !~ /= *\$env:WIN_BAZEL_OUTPUT_ROOT[ \t]*$/)
        print at ": the Windows output root is not release-only"
      if (l ~ /\$diskCache *= / && l !~ /= *\$env:WIN_CACHE_DIR /)
        print at ": the Windows disk cache is not release-only"
      if (l ~ /Set-JobEnv \047WIN_(BAZEL_OUTPUT_ROOT|CACHE_DIR)\047/ && l !~ /DIR\047 \(\$releaseRoot|ROOT\047 \$releaseRoot/)
        print at ": the Windows output root or disk cache is not under the release root"
      if (match(l, /(& \$bazel|& \$env:BAZEL_CMD|^[ \t]*bazelisk|\(bazelisk) +[^ ]+/) &&
          substr(l, RSTART, RLENGTH) !~ / (@startup|"?--output_user_root=.*|--version)$/)
        print at ": a Windows Bazel command without the release output root"
      if (l ~ /bazel(isk)?[ \t]([^;|]*[ \t])?(vendor|fetch)([ \t)]|$)/ && l !~ /^[ \t]*echo/ && l !~ /--output_base=/)
        print at ": bazel vendor or fetch without an output base of its own (--output_base)"
      if (l ~ /(^|[ \t])(VENDOR_)?OUTPUT_BASE=/ && l !~ /OUTPUT_BASE="\$\(mktemp -d /)
        print at ": the vendor output base is not a new temporary directory"
      if (l ~ /--repository_cache=/) {
        v = value(l, "--repository_cache=")
        if (v != "${REPO_CACHE}" && v != "$REPO_CACHE" && v != "C:/bazel-repo")
          print at ": --repository_cache is not release-only (" v ")"
      }
      if (l ~ /(^|[ \t])REPO_CACHE=/ && l !~ /REPO_CACHE="(\$\{RUNNER_TEMP\}|\$VENDOR_DIR)\//)
        print at ": REPO_CACHE is not release-only"
    }
    function step_end() {
      if (vendor_at && !unseeded)
        print vendor_at ": vendor-deps.sh without CI_BAZEL_REPO_CACHE: \"\" in its step"
      vendor_at = 0; unseeded = 0
    }
    function check(l, at,    t, rest, n, i, cmds) {
      if (l ~ /BAZEL_CACHE_HOST|BAZEL_CACHE_AUTH_RC|BAZEL_REMOTE_CACHE_URL|bazel-remote-cache|remote[-_]cache[-_]docker[-_]args|--config[= ]["\047]?remote-cache|--remote_executor/)
        print at ": names the shared cache"
      t = l
      gsub(/"--remote_cache="|\047--remote_cache=\047/, "", t)
      gsub(/--remote_cache=([ )]|$)/, " ", t)
      if (t ~ /--remote_cache/) print at ": --remote_cache with a value"
      t = l
      gsub(/--remote_upload_local_results=false/, "", t)
      if (t ~ /remote_upload_local_results/) print at ": uploads local results"
      if (l ~ /CI_WIN_CACHE_DIR/) print at ": uses the shared disk cache (CI_WIN_CACHE_DIR)"
      if (l ~ /CI_WIN_BAZEL_OUTPUT_ROOT/ && l !~ /\+ \047\/r\047[ \t]*$/)
        print at ": uses the shared output root (CI_WIN_BAZEL_OUTPUT_ROOT)"
      own(l, at)
      # Each command of a line needs the flags itself.
      n = split(l, cmds, /&&|\|\||;/)
      for (i = 1; i <= n; i++) {
        rest = cmds[i]
        if (rest ~ /^[ \t]*echo /) continue
        while (match(rest, /--config[= ]["\047]?(\$\{?BAZEL_CI_CONFIG|ci([^A-Za-z0-9_]|$)|windows)/)) {
          rest = substr(rest, RSTART + RLENGTH)
          if (rest !~ /--remote_cache=([ )"\047]|$)/ || rest !~ /--remote_upload_local_results=false/)
            print at ": a ci or Windows config without --remote_cache= --remote_upload_local_results=false behind it"
        }
      }
    }
    /^[ \t]*#/ { next }
    /^ *- / { step_end() }
    /CI_BAZEL_REPO_CACHE: ""[ \t]*$/ { unseeded = 1 }
    FILENAME ~ /\.yml$/ && /vendor-deps\.sh/ { vendor_at = FNR }
    {
      if (buf == "") start = FNR
      l = $0
      if (l ~ /\\$/) { sub(/\\$/, " ", l); buf = buf l; next }
      check(buf l, start); buf = ""
    }
    END { if (buf != "") check(buf, start); step_end() }
  ' "$1"
}
for f in "${RELEASE_BUILD_FILES[@]}"; do
  if [ ! -f "${f}" ]; then
    # Only a tree with this script must have every file; a fixture has a few.
    [ ! -f tools/ci/check-workflow-shape.sh ] ||
      err "${f}: listed in RELEASE_BUILD_FILES but missing; rename it there too (release-cache)"
    continue
  fi
  rc_hits="$(release_cache_hits "${f}")"
  [ -z "${rc_hits}" ] || err "${f}: a release build must not use the shared build cache (release-cache):
${rc_hits}"
done

# --- (container-name) each job names its own containers ---------------------
# Jobs of one workflow can land on runners that share one Docker daemon, and
# each job runs `docker rm -f <name>` before it starts a container. So within
# a workflow file, the literal prefix of a container name (the text of a
# `NAME=` assignment or a `--name` value up to the first `$`, a quote or a
# space) belongs to one job: two jobs with one prefix would remove each
# other's containers. A name that starts with a variable has no literal
# prefix and is not checked.
container_name_records() { # file -> prefix <tab> job
  awk -v tab="${TAB}" '
    /^[[:space:]]*#/ { next }
    /^jobs:[[:space:]]*$/ { injobs=1; next }
    injobs && /^[^[:space:]#]/ { injobs=0 }
    injobs && /^  [^[:space:]#]/ {
      job=$0; sub(/^  /, "", job); sub(/[ \t]*:.*$/, "", job); gsub(/["\047]/, "", job); next
    }
    !injobs || job == "" { next }
    {
      line=$0
      while (match(line, /(^|[^A-Za-z0-9_])NAME=|--name[ =]+/)) {
        line=substr(line, RSTART + RLENGTH)
        p=line; sub(/^["\047]/, "", p); sub(/[$"\047[:space:]\\].*$/, "", p)
        if (p != "") printf "%s%s%s\n", p, tab, job
      }
    }
  ' "$1"
}
for wf in ${WORKFLOWS[@]+"${WORKFLOWS[@]}"}; do
  [ -n "${wf}" ] || continue
  while IFS="${TAB}" read -r cn_prefix cn_jobs; do
    [ -n "${cn_prefix}" ] || continue
    err "${wf}: container name prefix '${cn_prefix}' is used by more than one job (${cn_jobs}); one job's docker rm -f would remove the other's container on a shared daemon (container-name)"
  done <<EOT
$(container_name_records "${wf}" | sort -u | awk -F "${TAB}" -v tab="${TAB}" '
    { n[$1]++; jobs[$1] = (jobs[$1] == "" ? $2 : jobs[$1] ", " $2) }
    END { for (p in n) if (n[p] > 1) printf "%s%s%s\n", p, tab, jobs[p] }')
EOT
done

# --- (step-vars) the fuzz lanes' shell parses and reads only defined variables
# A misspelled or never-defined variable fails a step under `set -u` every
# night; no YAML or action linter reports it. Checked for the jobs below
# that the workflow has (tools/ci/check-workflow-step-vars.py).
if [ -f tools/ci/check-workflow-step-vars.py ] && command -v python3 >/dev/null 2>&1; then
  for sv in "pipeline-nightly.yml fuzz-css fuzz-html fuzz-packs fuzz-url fuzz-url-arm64 fuzz-js" \
            "pipeline-pr.yml fuzz-smoke"; do
    read -r sv_wf sv_jobs <<<"${sv}"
    sv_path=".github/workflows/${sv_wf}"
    [ -f "${sv_path}" ] || continue
    sv_present=()
    for j in ${sv_jobs}; do
      grep -q "^  ${j}:\$" "${sv_path}" && sv_present+=("${j}")
    done
    [ ${#sv_present[@]} -gt 0 ] || continue
    if ! sv_out="$(python3 -I tools/ci/check-workflow-step-vars.py "${sv_path}" "${sv_present[@]}" 2>&1)"; then
      err "a fuzz lane step does not parse or reads an undefined variable (step-vars):
${sv_out}"
    fi
  done
fi

if [ "${status}" -ne 0 ]; then
  echo "::error::workflow-shape gate FAILED -- see the matched paths above" >&2
  exit 1
fi
echo "Workflow-shape gate passed."
