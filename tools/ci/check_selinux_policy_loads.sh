#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Check that the shipped SELinux policy module loads on EL9.
#
# The generic rpm (the one EL9 hosts install) carries a policy module that is
# compiled in the dev image, not on EL9: install/rpm/build.sh runs
# install/rpm/selinux/build_policy.sh there. A module written by a policy
# compiler newer than the target's libsepol understands does not load, and
# the package's %post only warns about it, so on an enforcing host the web
# server silently cannot reach the optimizer daemon. This check compiles the
# module the same way, in the same image, and installs it into an EL9
# targeted policy store (`semodule -n -i`: build the policy in the store,
# no running SELinux needed). It fails when the module does not load, or
# when its file contexts are missing from the built policy.
#
# Usage: tools/ci/check_selinux_policy_loads.sh [options]
#   --builder-image REF  image that compiles the module (default: the dev
#                        image for docker/, named and if missing built by
#                        tools/ci/ensure-dev-image.sh)
#   --target-image REF   image whose targeted store loads it
#                        (default: almalinux:9)
#   --arch ARCH          dev image arch (default: x64)
#   --require-recipe     fail when install/rpm/selinux/build_policy.sh is
#                        missing instead of skipping (the nightly passes it,
#                        so a moved or renamed recipe cannot pass silently)
# Run from the repository root. Needs docker.
set -euo pipefail

BUILDER_IMAGE=""
TARGET_IMAGE="almalinux:9"
ARCH="x64"
REQUIRE_RECIPE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --builder-image) BUILDER_IMAGE="${2:?--builder-image needs a REF}"; shift 2 ;;
    --target-image) TARGET_IMAGE="${2:?--target-image needs a REF}"; shift 2 ;;
    --arch) ARCH="${2:?--arch needs a value}"; shift 2 ;;
    --require-recipe) REQUIRE_RECIPE=1; shift ;;
    -h|--help) sed -n '5,28p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

ROOT="$(pwd)"
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# A branch from before the recipe moved into its own script has nothing
# this check can build the same way the package build does.
if [ ! -f "${ROOT}/install/rpm/selinux/build_policy.sh" ]; then
  if [ "${REQUIRE_RECIPE}" = 1 ]; then
    echo "::error::install/rpm/selinux/build_policy.sh not found, and --require-recipe is set: the policy module recipe was moved or renamed, so this check cannot build it" >&2
    exit 1
  fi
  echo "::notice::install/rpm/selinux/build_policy.sh is not on this branch: nothing to check"
  exit 0
fi
for f in install/rpm/selinux/pagespeed-optimizer.te \
         install/rpm/selinux/pagespeed-optimizer.fc; do
  [ -f "${ROOT}/${f}" ] || { echo "::error::${f} not found; run from the repository root" >&2; exit 2; }
done

if [ -z "${BUILDER_IMAGE}" ]; then
  BUILDER_IMAGE="$(bash "${HERE}/ensure-dev-image.sh" "${ARCH}" docker)"
fi
# shellcheck source=tools/ci/docker_pull_retry.sh
. "${HERE}/docker_pull_retry.sh"
# Up to six tries per image (two rounds of the helper's three), backing off
# 20 s and 40 s inside a round and 60 s between the rounds.
export DOCKER_PULL_RETRY_SLEEP_UNIT="${DOCKER_PULL_RETRY_SLEEP_UNIT:-20}"
# The builder is usually the locally built dev image, which the helper
# finds in the local store without contacting a registry.
docker_pull_retry "${BUILDER_IMAGE}" || { sleep 60; docker_pull_retry "${BUILDER_IMAGE}"; }
docker_pull_retry "${TARGET_IMAGE}" || { sleep 60; docker_pull_retry "${TARGET_IMAGE}"; }

WORK="$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/selinux-policy-check.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT
chmod 777 "${WORK}"

echo "== Compile the module in ${BUILDER_IMAGE}"
# As root, like the package build in a container, so the on-demand install
# of the devel package can run when the image lacks it.
docker run --rm --user 0 --entrypoint bash \
  -v "${ROOT}/install/rpm/selinux:/src:ro" -v "${WORK}:/out" \
  "${BUILDER_IMAGE}" -c '
    set -euo pipefail
    checkmodule -V || true
    bash /src/build_policy.sh /tmp/policy
    install -m 644 /tmp/policy/pagespeed-optimizer.pp /out/
    chmod -R a+rwX /out'
[ -s "${WORK}/pagespeed-optimizer.pp" ] || { echo "::error::the policy module was not built" >&2; exit 1; }

echo "== Load it into the targeted policy store of ${TARGET_IMAGE}"
rc=0
docker run --rm --user 0 -v "${WORK}:/w:ro" "${TARGET_IMAGE}" bash -c '
  set -uo pipefail
  for a in 1 2 3; do
    dnf -q -y --setopt=install_weak_deps=False install \
      selinux-policy-targeted policycoreutils >/dev/null && break
    [ "$a" -lt 3 ] || { echo "dnf install failed" >&2; exit 3; }
    sleep $((a * 10))
  done
  rpm -q libsepol policycoreutils selinux-policy-targeted
  cp /w/pagespeed-optimizer.pp /tmp/
  semodule -n -i /tmp/pagespeed-optimizer.pp || exit 1
  modules="$(semodule -n -l)" || exit 1
  grep -q "^pagespeed-optimizer" <<<"${modules}" || { echo "module not listed after install" >&2; exit 1; }
  grep -q "pagespeed_cache_t" /etc/selinux/targeted/contexts/files/file_contexts || { echo "file contexts missing from the built policy" >&2; exit 1; }
  echo "pagespeed-optimizer loads; file contexts present"' || rc=$?

case "${rc}" in
  0) echo "PASS: the policy module built in ${BUILDER_IMAGE} loads on ${TARGET_IMAGE}" ;;
  3) echo "::error::could not install the SELinux tools in ${TARGET_IMAGE}" >&2; exit 1 ;;
  *) echo "::error::the policy module built in ${BUILDER_IMAGE} does not load on ${TARGET_IMAGE}; hosts of that release would install the package without it" >&2; exit 1 ;;
esac
