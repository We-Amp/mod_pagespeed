#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Merge-queue check for the full tier on request (docs/ci/pipelines.md,
# "Full tier on request"). Fails closed.
#
# A pull request that carries the label `ci:full-once` asks for the full tier
# (.github/workflows/full-on-request.yml), which reports the check run
# `Full tier result` on the pull request's head commit. While the label is on
# the pull request, it may merge only after that check is green on its
# current head: this script runs in the merge group, and a non-zero exit
# fails the PR tier and with it `CI gate`, so the entry leaves the queue,
# whoever queued it. Removing the label lifts the requirement.
#
# The workflow reads this file from the default branch and runs it with bash,
# never from the queued tree.
#
# Env: DEFAULT_BRANCH, HEAD_SHA (merge group head sha), GITHUB_REPOSITORY,
# GH_TOKEN (checks: read and pull-requests: read). Run from a checkout whose
# origin/<DEFAULT_BRANCH> was fetched just before, with full history.
#
# The pull requests of the group are derived as in queue_fork_guard.sh: one
# squash commit per pull request between origin/<DEFAULT_BRANCH> and
# HEAD_SHA, the number being the last "(#N)" of its subject. Entries ahead of
# this one in a stacked queue are checked too.
#
# Per labelled pull request, the label and the head sha are read from the
# API (not from an event payload), and the check runs named
# `Full tier result` of the GitHub Actions app on that head sha are listed
# across all check suites (filter=all): removing and adding the label again
# starts a new workflow run, and so a new suite, next to the old one. The
# newest check run (highest id: ids grow with creation) decides, and it must
# be completed with conclusion success. A stale red next to a newer green
# passes; a stale green next to a newer red, queued or running one fails.
#
# Fails (exit 1) on: no check run, a newest check run that is not a
# completed success, an API error after three tries, a response that does
# not parse, more check runs than one page holds, and a group whose shape
# is not one squash commit per pull request.
#
# Env for tests: FRC_RETRY_DELAY (seconds before a retry, default 2).

set -euo pipefail

LABEL="ci:full-once"
CHECK_NAME="Full tier result"
# The GitHub Actions app: no other integration can post the check that counts.
ACTIONS_APP_ID=15368
RETRY_DELAY="${FRC_RETRY_DELAY:-2}"

refuse() { echo "::error::full tier check: $*" >&2; exit 1; }

summary() {
  echo "$1"
  if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    printf '%s\n' "- $1" >> "${GITHUB_STEP_SUMMARY}" || true
  fi
}

# gh api with three tries; prints the body.
api() {
  local out tries=0
  while :; do
    tries=$((tries + 1))
    if out="$(gh api "$1")"; then
      printf '%s' "${out}"
      return 0
    fi
    [ "${tries}" -lt 3 ] || return 1
    sleep "${RETRY_DELAY}"
  done
}

command -v jq >/dev/null 2>&1 || refuse "jq is not available"
[ -n "${DEFAULT_BRANCH:-}" ] || refuse "DEFAULT_BRANCH is not set"
[ -n "${HEAD_SHA:-}" ] || refuse "HEAD_SHA is not set"
[ -n "${GITHUB_REPOSITORY:-}" ] || refuse "GITHUB_REPOSITORY is not set"
main_ref="origin/${DEFAULT_BRANCH}"
git rev-parse -q --verify "${main_ref}^{commit}" >/dev/null 2>&1 || refuse "${main_ref} is not available"
git merge-base --is-ancestor "${main_ref}" "${HEAD_SHA}" 2>/dev/null ||
  refuse "${main_ref} is not an ancestor of the merge group head"

shas="$(git rev-list "${main_ref}..${HEAD_SHA}")"
[ -n "${shas}" ] || refuse "empty merge group (${main_ref}..${HEAD_SHA} holds no commits)"
n_range="$(printf '%s\n' "${shas}" | wc -l | tr -dc '0-9')"
[ "${n_range}" -le 10 ] || refuse "merge group holds ${n_range} commits; more than 10 is not a queue group"
[ -z "$(git rev-list --min-parents=2 "${main_ref}..${HEAD_SHA}")" ] ||
  refuse "merge group holds a merge commit; the queue must squash"

prs=""
for sha in ${shas}; do
  subject="$(git log -1 --format=%s "${sha}")"
  n="$(printf '%s\n' "${subject}" | grep -oE '\(#[0-9]+\)' | tail -n 1 | tr -dc '0-9' || true)"
  [ -n "${n}" ] || refuse "commit ${sha} has no PR number in its subject"
  case " ${prs} " in *" ${n} "*) refuse "PR #${n} maps to more than one commit" ;; esac
  prs="${prs} ${n}"
done

failed=0
for n in ${prs}; do
  pr="$(api "repos/${GITHUB_REPOSITORY}/pulls/${n}")" || refuse "could not read PR #${n} after 3 tries"
  row="$(printf '%s' "${pr}" | jq -r --arg l "${LABEL}" \
    '[(.head.sha // ""), (([.labels[]?.name] | index($l)) != null | tostring)] | @tsv' 2>/dev/null)" ||
    refuse "could not parse PR #${n}"
  head="${row%%$'\t'*}"
  labelled="${row#*$'\t'}"
  grep -qxE '[0-9a-f]{40}' <<<"${head}" || refuse "PR #${n} has no readable head sha"
  case "${labelled}" in
    false) summary "PR #${n}: no ${LABEL} label, nothing to check"; continue ;;
    true) ;;
    *) refuse "could not read the labels of PR #${n}" ;;
  esac

  runs="$(api "repos/${GITHUB_REPOSITORY}/commits/${head}/check-runs?check_name=Full%20tier%20result&filter=all&app_id=${ACTIONS_APP_ID}&per_page=100")" ||
    refuse "could not list the check runs of PR #${n} (${head}) after 3 tries"
  # The newest check run of that name on that sha, across every suite.
  newest="$(printf '%s' "${runs}" | jq -r --arg c "${CHECK_NAME}" --arg h "${head}" '
    if (.check_runs | type) != "array" or (.total_count | type) != "number" then "unparseable"
    elif .total_count > (.check_runs | length) then "truncated"
    else [.check_runs[] | select(.name == $c and .head_sha == $h)]
      | if length == 0 then "none"
        else (max_by(.id) | [(.id | tostring), (.status // ""), (.conclusion // "")] | @tsv)
        end
    end' 2>/dev/null)" || refuse "could not parse the check runs of PR #${n}"
  case "${newest}" in
    unparseable) refuse "could not parse the check runs of PR #${n}" ;;
    truncated) refuse "PR #${n} has more '${CHECK_NAME}' check runs than one page holds; cannot decide" ;;
    none)
      summary "PR #${n}: ${LABEL} but no '${CHECK_NAME}' check on its head ${head}; wait for the full tier, or remove the label"
      failed=1
      continue
      ;;
  esac
  id="${newest%%$'\t'*}"
  rest="${newest#*$'\t'}"
  status="${rest%%$'\t'*}"
  conclusion="${rest#*$'\t'}"
  if [ "${status}" = "completed" ] && [ "${conclusion}" = "success" ]; then
    summary "PR #${n}: ${LABEL}, '${CHECK_NAME}' is green on its head ${head} (check run ${id})"
  else
    summary "PR #${n}: ${LABEL}, the newest '${CHECK_NAME}' on its head ${head} is ${status}/${conclusion:-none} (check run ${id}); queue it after the full tier is green, or remove the label"
    failed=1
  fi
done

if [ "${failed}" != 0 ]; then
  echo "::error::a pull request labelled ${LABEL} has no green '${CHECK_NAME}' on its head" >&2
  exit 1
fi
echo "every pull request labelled ${LABEL} in this group has a green full tier on its head"
