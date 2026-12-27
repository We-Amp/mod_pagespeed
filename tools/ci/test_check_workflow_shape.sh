#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Test for tools/ci/check-workflow-shape.sh against the fixtures in
# tools/ci/testdata/workflow-shape/ (see the README.md there).
#
# Run: tools/ci/test_check_workflow_shape.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
CHECK="${HERE}/check-workflow-shape.sh"
FIX="${HERE}/testdata/workflow-shape"

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

# The good tree passes.
if out=$(bash "$CHECK" "${FIX}/good" 2>&1); then
  pass "good tree passes"
else
  fail "good tree rejected: $out"
fi

expect_good() { # <fixture-dir>
  local dir="$1" out
  if out=$(bash "$CHECK" "${FIX}/${dir}" 2>&1); then
    pass "${dir} passes"
  else
    fail "${dir} rejected: $out"
  fi
}

expect_bad() { # <fixture-dir> <message substring>
  local dir="$1" want="$2" out
  if out=$(bash "$CHECK" "${FIX}/${dir}" 2>&1); then
    fail "${dir}: passed unexpectedly"
  elif ! grep -qF -- "$want" <<<"$out"; then
    fail "${dir}: failed but without '${want}': $out"
  elif [ "${want}" != "fleet-scope" ] && grep -qF "(fleet-scope)" <<<"$out"; then
    # Every fixture carries the fleet-scope step, so it fails only for its own defect.
    fail "${dir}: failed for '${want}' but also for fleet-scope: $out"
  else
    pass "${dir} rejected (${want})"
  fi
}

expect_bad bad-pr-target 'rule a'
expect_bad bad-caller-steps 'rule b'
expect_bad bad-caller-fleet 'rule b'
expect_bad bad-caller-expression 'rule b'
expect_bad bad-caller-foreign-uses 'rule b'
expect_bad bad-caller-full-ref 'rule b'
expect_bad bad-local-uses 'rule c'
expect_bad bad-fleet-literal 'rule d'
expect_bad bad-routing-drift 'rule d'
expect_bad bad-hosted-label 'rule d'
expect_bad bad-guard-missing 'fleet guard'
expect_bad bad-guard-drift 'fleet guard'
expect_bad bad-guard-path-drift 'fleet guard'
expect_bad bad-guard-only-drift 'fleet guard'
expect_bad bad-guard-iis-only-term 'fleet-iis guard'
expect_bad bad-guard-iis-no-fork 'fleet-iis guard'
expect_bad bad-guard-iis-class 'fleet-iis'
expect_bad bad-guard-iis-path-drift 'fleet-iis guard'
expect_bad bad-guard-hyperv-class 'fleet-hyperv job'
expect_bad bad-switch-guard 'switch-routed job'
expect_bad bad-switch-drift 'rule d'
expect_bad bad-switch-iis-class 'rule d'
expect_bad bad-switch-path-drift 'switch-routed job'
expect_bad bad-guard-only-switch-drift 'fleet guard'
expect_bad bad-guard-status-drift 'fleet guard'
expect_bad bad-guard-status-missing 'fleet guard'
expect_bad bad-write-fleet 'rule f'
expect_bad bad-write-workflow 'rule f'
expect_bad bad-no-top-perms 'no top-level permissions'
expect_bad bad-write-quoted 'rule f'
expect_bad bad-write-single-quoted 'rule f'
expect_bad bad-write-flow 'rule f'
expect_bad bad-multiline-runson 'multi-line runs-on'
expect_bad bad-env-fleet 'rule g'
expect_bad bad-secret-fleet 'rule g'
expect_bad bad-secret-toplevel-env 'rule g'
expect_bad bad-secret-index 'rule g'
expect_bad bad-secret-tojson 'rule g'
expect_bad bad-secret-inherit 'rule g'
expect_bad bad-secret-uses-job 'rule g'
# release-env: a job of the release environment refuses a dry run and a candidate.
expect_good good-release-env
expect_bad bad-release-env-no-candidate 'rule release-env'
expect_bad bad-release-env-no-dry-run 'rule release-env'
expect_bad bad-release-env-no-rehearsal 'rule release-env'
expect_bad bad-release-env-no-if 'rule release-env'
# release-env, the nginx.org lane: a dispatch on master for module_tag, pinned.
expect_good good-nginxorg-lane
for d in tag-ref no-ref-check no-tag-check bot-allowed push no-dry-run ref-name input-in-run checkout-master skips-plan \
  plan-if-always plan-if-not-cancelled guard-step-if guard-step-coe guard-extra-step allowed-refs-reassigned dry-run-or-true release-if-always; do
  expect_bad "bad-nginxorg-${d}" 'rule release-env'
done
# adopt-shape: the adoption conditions, the artifacts an adopting run holds
# and the adopt job's own uploads match tools/ci/release_adopt.py.
expect_good good-adopt
expect_bad bad-adopt-ungated 'adopt-shape'
expect_bad bad-adopt-not-in-schema 'adopt-shape'
expect_bad bad-adopt-provenance-unnamed 'adopt-shape'
# slsa: the SLSA generic generator, by version tag, from a release lane, with
# upload-assets false; its call job may hold the generator's write permissions.
expect_good good-slsa
expect_bad bad-slsa-sha-ref '(slsa)'
expect_bad bad-slsa-other-builder '(slsa)'
expect_bad bad-slsa-upload '(slsa)'
expect_bad bad-slsa-extra-permission '(slsa)'
expect_bad bad-slsa-continue-on-error '(slsa)'
expect_bad bad-slsa-secrets-block '(slsa)'
expect_bad bad-slsa-extra-with '(slsa)'
expect_bad bad-slsa-permissions-flow '(slsa)'
expect_bad bad-slsa-not-release-lane '(slsa)'
expect_bad bad-slsa-caller-not-release-lane '(slsa)'
expect_bad bad-slsa-secret 'rule g'
# env-tag-ref: a job of the release environment refuses a branch ref in its if:.
expect_good good-env-tag-ref
expect_good good-env-tag-ref-nginxorg
for d in module-no-ref module-no-tag mapping expression other-workflow nginxorg-unguarded or always \
  case case-quoted defaults custom-shell negated nginxorg-defaults nginxorg-pin-elsewhere inverted; do
  expect_bad "bad-env-tag-ref-${d}" 'rule env-tag-ref'
done
# repo-ref: this repository by @master, or by @ci-dev only under refs/heads/ci-dev.
expect_good good-repo-ref-ci-dev
expect_good good-repo-ref-reusable
for d in ci-dev-unguarded ci-dev-or ci-dev-negated ci-dev-always ci-dev-not-anchored ci-dev-inverted reusable-ci-dev reusable-other-branch case-owner step-action; do
  expect_bad "bad-repo-ref-${d}" 'rule repo-ref'
done
expect_bad bad-write-call-job 'rule f'
expect_bad bad-adopt-download 'adopt-shape'
expect_bad bad-adopt-pattern 'adopt-shape'
expect_bad bad-adopt-uploads 'adopt-shape'
expect_bad bad-adopt-rehash 'does not download the re-uploaded artifact'
# sign-secrets: the signing jobs read secrets only inside their step named Sign.
expect_bad bad-sign-secret-job-env 'sign-secrets'
expect_bad bad-sign-secret-other-step 'sign-secrets'
expect_bad bad-sign-step-renamed 'sign-secrets'
expect_good good-queue-guard
expect_bad bad-queue-guard-from-tree 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-extra-command 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-trailing-text 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-trailing-comment 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-interpolated 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-other-read 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-truncated-name 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-glob-read 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-brace-read 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-find-read 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-dot-source 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-github-env 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-absent 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-renamed 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-wrong-job 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-continue-on-error 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-quoted-key 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-quoted-shell 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-wrong-if 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-not-after-checkout 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-checkout-env 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-job-env 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-step-env-extra 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-path-env 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-bash-env-top 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-git-config-job 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-vendor-no-needs 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-vendor-if 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-vendor-missing 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-push-step-missing 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-push-step-renamed 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-push-step-extra-command 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-push-step-wide 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-dispatch-step-missing 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-dispatch-step-extra-command 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-steps-misordered 'queue-guard-reads-default-branch'
# queue-route: fork pull requests in a merge group run on hosted runners.
expect_good good-queue-route
expect_good good-queue-route-merge-group
expect_bad bad-queue-route-merge-group-bare 'neither a hosted label'
expect_bad bad-queue-route-old-switch 'queue routing expression'
# The long-job runner subset is not a pull request tier class.
expect_bad bad-queue-route-fast-class 'pipeline-pr.yml may not use'
expect_bad bad-queue-route-fast-class-fleet-only 'pipeline-pr.yml may not use'
expect_bad bad-queue-route-no-needs 'does not list changes in its needs'
expect_bad bad-queue-route-iis-old-route 'queue routing expression'
expect_bad bad-queue-route-needs-prefix 'does not list changes in its needs'
expect_bad bad-queue-route-plain-fleet-only 'queue routing expression'
expect_bad bad-queue-route-fleet-only-no-route-guard 'fleet-only queue guard'
expect_bad bad-queue-route-write-job 'only lock-push may write'
expect_bad bad-queue-route-lock-push-if "job 'lock-push' must carry exactly"
expect_bad bad-queue-route-id-token 'id-token'
expect_bad bad-queue-route-id-token-bare 'id-token'
expect_bad bad-queue-route-write-next-line 'only lock-push may write'
expect_bad bad-queue-route-write-all-next-line 'only lock-push may write'
expect_bad bad-queue-route-lock-push-runs-tree-code "job 'lock-push' must be exactly its spec text"
expect_bad bad-queue-route-lock-push-extra-step "job 'lock-push' must be exactly its spec text"
expect_bad bad-queue-route-lock-push-no-actor-term "job 'lock-push' must carry exactly"
expect_bad bad-queue-guard-pipe-to-bash 'queue-guard-reads-default-branch'
expect_bad bad-queue-route-iis-no-route-term 'fleet-iis queue guard'
expect_bad bad-queue-route-iis-switch-guard 'fleet-iis queue guard'
expect_good good-queue-route-iis-retry
expect_bad bad-queue-route-iis-retry-other-output 'fleet-iis queue guard'
expect_bad bad-queue-route-iis-narrowed-other-job 'fleet-iis queue guard'
expect_bad bad-guard-iis-output-narrowed 'fleet-iis guard'
expect_bad bad-queue-route-missing-fails-open 'queue-route'
expect_bad bad-queue-route-step-absent 'queue-route'
expect_bad bad-queue-route-output-missing 'queue-route'
expect_bad bad-queue-route-vendor-output 'defines an output named route'
expect_bad bad-queue-route-after-diff 'queue-route'
expect_bad bad-queue-guard-case-ignores-exit 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-no-id 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-stale-fetch 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-no-fetch 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-plain-bash 'queue-guard-reads-default-branch'
# vendor-if-fleet-only: good-queue-guard has vendor with exactly
# `if: ${{ needs.changes.outputs.fleet == 'true' }}` (accepted above); any other if: is rejected.
expect_bad bad-queue-guard-vendor-if-always 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-vendor-if-heavy 'queue-guard-reads-default-branch'
expect_bad bad-queue-guard-vendor-if-not-false 'queue-guard-reads-default-branch'
# fleet-scope-step-spec: good-queue-guard and good/ carry the spec step (accepted above).
expect_bad bad-fleet-scope-extra-command 'fleet-scope'
expect_bad bad-fleet-scope-renamed 'fleet-scope'
expect_bad bad-fleet-scope-extra-env 'fleet-scope'
expect_bad bad-fleet-scope-outputs-missing 'fleet-scope'
# fleet-scope-reads-default-branch
expect_bad bad-fleet-scope-reads-tree 'fleet-scope'
# fleet-scope-short-circuit-removed
expect_bad bad-fleet-scope-short-circuit-removed 'fleet-scope'
# fleet-scope-position
expect_bad bad-fleet-scope-before-fork-guard 'fleet-scope'
expect_bad bad-fleet-scope-after-diff 'fleet-scope'
# fleet-scope docs lane: the step passes DOCS_LANE and the pull request /
# merge group base, a merge group reaches the script, and no workflow runs the
# classifier itself.
expect_bad bad-fleet-scope-merge-group-inline 'fleet-scope'
expect_bad bad-fleet-scope-docs-lane-missing 'fleet-scope'
expect_bad bad-fleet-scope-base-from-head 'fleet-scope'
expect_bad bad-docs-only-from-tree 'docs_only.sh is named in a workflow'
expect_bad bad-event-guard-missing 'event-guard'
expect_bad bad-event-guard-unreached 'event-guard'
expect_bad bad-event-guard-extra-command 'event-guard'
expect_bad bad-event-guard-allowed 'event-guard'
expect_bad bad-event-guard-always 'event-guard'
expect_bad bad-event-guard-cancelled 'event-guard'
expect_bad bad-event-guard-refs-widened 'event-guard'
expect_bad bad-event-guard-actor-check-removed 'event-guard'
expect_bad bad-event-guard-queue-ref-check-removed 'event-guard'
expect_bad bad-event-guard-fork-check-removed 'event-guard'
expect_bad bad-event-guard-relay-failure 'event-guard'
expect_bad bad-event-guard-relay-or 'event-guard'
expect_bad bad-event-guard-relay-multiline 'event-guard'
expect_bad bad-event-guard-relay-or-always 'event-guard'
expect_bad bad-event-guard-relay-or-failure 'event-guard'
expect_bad bad-event-guard-relay-case 'event-guard'
expect_bad bad-event-guard-relay-literal 'event-guard'
expect_bad bad-event-guard-relay-plain-multiline 'event-guard'
expect_bad bad-event-guard-relay-quoted-if 'event-guard'
expect_bad bad-event-guard-relay-quoted-coe 'event-guard'
expect_bad bad-event-guard-unnamed-queue-ref 'event-guard'
expect_bad bad-event-guard-unnamed-wide-ref 'event-guard'
expect_bad bad-event-guard-relay-guard-or-always "job 'relay' has an if:"
expect_bad bad-event-guard-relay-guard-or-failure "job 'relay' has an if:"
expect_bad bad-event-guard-relay-negated-guard "job 'relay' has an if:"
expect_bad bad-event-guard-relay-guard-eq-false "job 'relay' has an if:"
expect_bad bad-event-guard-relay-always-space "job 'relay' has an if:"
expect_bad bad-event-guard-relay-not-equal "job 'relay' has an if:"
expect_bad bad-event-guard-relay-quoted-paren "job 'relay' has an if:"
expect_good good-event-guard-relay-paren
expect_bad bad-event-guard-relay-success-eq-zero "job 'relay' has an if:"
expect_bad bad-event-guard-relay-success-lt "job 'relay' has an if:"
expect_bad bad-event-guard-relay-success-format "job 'relay' has an if:"
expect_bad bad-event-guard-relay-key-space "job 'relay' has an if:"
expect_bad bad-event-guard-relay-quoted-key-space "job 'relay' has an if:"
expect_bad bad-event-guard-relay-five-space "job 'relay' has an if:"
expect_bad bad-event-guard-relay-literal-hash "job 'relay' has an if:"
expect_bad bad-event-guard-relay-block-clip "job 'relay' has an if:"
expect_bad bad-yaml-alias 'yaml-alias'
expect_bad bad-yaml-anchor 'yaml-alias'
expect_bad bad-yaml-merge-key 'yaml-alias'
expect_good good-event-guard-relay-bare-success
# pipeline-full.yml admits schedule (the nightly calls it) and no other new event.
expect_good good-event-guard-full-schedule
expect_bad bad-event-guard-full-extra-event 'event-guard'
expect_bad bad-event-guard-full-old-list 'event-guard'
# TOOLCHAIN_IMAGE_VERIFY must mirror the job's own runs-on condition.
expect_good good-verify-match
expect_good good-verify-literal-required
expect_bad bad-verify-drift 'verify-parity'
expect_bad bad-verify-literal-auto 'verify-parity'
expect_bad bad-verify-missing 'sets no TOOLCHAIN_IMAGE_VERIFY'
expect_bad bad-verify-flow-env 'unsupported form'
expect_bad bad-verify-alias-env 'unsupported form'
expect_bad bad-verify-step-level 'unsupported form'
expect_bad bad-verify-reformatted-missing 'sets no TOOLCHAIN_IMAGE_VERIFY'
expect_bad bad-verify-swapped 'TRUE branch of runs-on'
expect_bad bad-token 'rule e'
expect_bad bad-ip 'rule e'
expect_bad bad-home 'rule e'
expect_bad bad-port 'rule e'
expect_bad bad-cache-host-bare 'cache-auth'
# release-cache: release packages are built without the shared cache.
expect_good good-release-cache
expect_bad bad-release-cache-host 'names the shared cache'
expect_bad bad-release-cache-helper 'names the shared cache'
expect_bad bad-release-cache-value '--remote_cache with a value'
expect_bad bad-release-cache-ci-config 'a ci or Windows config without'
expect_bad bad-release-cache-order 'a ci or Windows config without'
expect_bad bad-release-cache-uploads 'a ci or Windows config without'
expect_bad bad-release-cache-win-disk 'uses the shared disk cache'
expect_bad bad-release-cache-win-root 'uses the shared output root'
expect_bad bad-release-cache-cache-root 'a cache directory that is not release-only'
expect_bad bad-release-cache-cache-dir 'CACHE_DIR is not release-only'
expect_bad bad-release-cache-mount 'mounts a cache directory that is not release-only'
expect_bad bad-release-cache-disk '--disk_cache is not release-only'
expect_bad bad-release-cache-win-literal-root '--output_user_root is not release-only'
expect_bad bad-release-cache-win-root-variable 'the Windows output root is not release-only'
expect_bad bad-release-cache-win-no-root 'a Windows Bazel command without the release output root'
expect_bad bad-release-cache-win-disk-variable 'the Windows disk cache is not release-only'
expect_bad bad-release-cache-win-job-env 'is not under the release root'
expect_bad bad-release-cache-vendor-base 'without an output base of its own'
expect_bad bad-release-cache-vendor-fixed-base 'the vendor output base is not a new temporary directory'
expect_bad bad-release-cache-vendor-repo '--repository_cache is not release-only'
expect_bad bad-release-cache-vendor-repo-variable 'REPO_CACHE is not release-only'
expect_bad bad-release-cache-two-commands 'config without --remote_cache='
expect_bad bad-release-cache-vendor-seed 'vendor-deps.sh without CI_BAZEL_REPO_CACHE: ""'
expect_bad bad-release-cache-missing 'listed in RELEASE_BUILD_FILES but missing'
# container-name: within a workflow, a container name prefix belongs to one job.
expect_good good-container-name
expect_bad bad-container-name-dup '(container-name)'
expect_bad bad-container-name-flag '(container-name)'

# ci-dev-full-input: the good tree's ci-dev caller has a full job that uses
# pipeline-full.yml@ci-dev (accepted by the good-tree case above); the same
# call at a feature ref is rejected (bad-caller-full-ref above).

# The repository itself passes (self-test).
REPO_ROOT="$(cd "${HERE}/../.." && pwd)"
if out=$(bash "$CHECK" "${REPO_ROOT}" 2>&1); then
  pass "repository tree passes"
else
  fail "repository tree rejected: $out"
fi

if [ "$FAILS" -ne 0 ]; then
  echo "$FAILS case(s) failed"
  exit 1
fi
echo "All workflow-shape gate cases passed"
