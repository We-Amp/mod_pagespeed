#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Check that the shipped SELinux policy module loads on EL8, EL9 and EL10,
# and that it labels the daemon's files there.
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
# when a path of the daemon does not get its label (matchpathcon). The EL8
# and EL10 packages are compiled on those releases, so for them the check
# compiles there too. EL10 needs its own label check: its policy reversed
# the /run alias, and a wrong label on the runtime directory keeps the
# daemon from starting.
#
# Usage: tools/ci/check_selinux_policy_loads.sh [options]
#   --builder-image REF  image that compiles the module (default: the dev
#                        image for docker/, named and if missing built by
#                        tools/ci/ensure-dev-image.sh)
#   --target-image REF   image whose targeted store loads it
#                        (default: almalinux:9)
#                        Without either option the check runs three pairs:
#                        dev image to EL9, EL8 to EL8 and EL10 to EL10.
#   --arch ARCH          dev image arch (default: x64)
#   --require-recipe     fail when install/rpm/selinux/build_policy.sh is
#                        missing instead of skipping (the nightly passes it,
#                        so a moved or renamed recipe cannot pass silently)
# Run from the repository root. Needs docker.
set -euo pipefail

BUILDER_IMAGE=""
TARGET_IMAGE=""
ARCH="x64"
REQUIRE_RECIPE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --builder-image) BUILDER_IMAGE="${2:?--builder-image needs a REF}"; shift 2 ;;
    --target-image) TARGET_IMAGE="${2:?--target-image needs a REF}"; shift 2 ;;
    --arch) ARCH="${2:?--arch needs a value}"; shift 2 ;;
    --require-recipe) REQUIRE_RECIPE=1; shift ;;
    -h|--help) sed -n '5,35p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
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

# The pairs to check, as "builder target".
PAIRS=()
if [ -z "${BUILDER_IMAGE}${TARGET_IMAGE}" ]; then
  PAIRS+=("almalinux:8 almalinux:8" "almalinux:10 almalinux:10")
fi
if [ -z "${BUILDER_IMAGE}" ]; then
  BUILDER_IMAGE="$(bash "${HERE}/ensure-dev-image.sh" "${ARCH}" docker)"
fi
PAIRS+=("${BUILDER_IMAGE} ${TARGET_IMAGE:-almalinux:9}")
# shellcheck source=tools/ci/docker_pull_retry.sh
. "${HERE}/docker_pull_retry.sh"
# Up to six tries per image (two rounds of the helper's three), backing off
# 20 s and 40 s inside a round and 60 s between the rounds.
export DOCKER_PULL_RETRY_SLEEP_UNIT="${DOCKER_PULL_RETRY_SLEEP_UNIT:-20}"

WORK="$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/selinux-policy-check.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

check_pair() {
  local builder="$1" target="$2" dir="$3" rc=0
  mkdir -p "${dir}"
  chmod 777 "${dir}"
  # The builder is usually the locally built dev image, which the helper
  # finds in the local store without contacting a registry.
  docker_pull_retry "${builder}" || { sleep 60; docker_pull_retry "${builder}"; } || return 1

  echo "== Compile the module in ${builder}"
  # As root, like the package build in a container, so the on-demand install
  # of the devel package can run when the image lacks it.
  docker run --rm --user 0 --entrypoint bash \
    -v "${ROOT}/install/rpm/selinux:/src:ro" -v "${dir}:/out" \
    "${builder}" -c '
      set -euo pipefail
      command -v make >/dev/null || dnf -q -y install make >/dev/null
      checkmodule -V || true
      bash /src/build_policy.sh /tmp/policy
      install -m 644 /tmp/policy/pagespeed-optimizer.pp /out/
      chmod -R a+rwX /out' || rc=$?
  if [ "${rc}" -ne 0 ] || [ ! -s "${dir}/pagespeed-optimizer.pp" ]; then
    echo "::error::the policy module was not built in ${builder}" >&2
    return 1
  fi

  docker_pull_retry "${target}" || { sleep 60; docker_pull_retry "${target}"; } || return 1
  echo "== Load it into the targeted policy store of ${target}"
  docker run --rm --user 0 -v "${dir}:/w:ro" "${target}" bash -c '
    set -uo pipefail
    for a in 1 2 3; do
      dnf -q -y --setopt=install_weak_deps=False install \
        selinux-policy-targeted policycoreutils libselinux-utils >/dev/null && break
      [ "$a" -lt 3 ] || { echo "dnf install failed" >&2; exit 3; }
      sleep $((a * 10))
    done
    rpm -q libsepol policycoreutils selinux-policy-targeted
    cp /w/pagespeed-optimizer.pp /tmp/
    semodule -n -s targeted -i /tmp/pagespeed-optimizer.pp || exit 1
    modules="$(semodule -n -s targeted -l)" || exit 1
    grep -q "^pagespeed-optimizer" <<<"${modules}" || { echo "module not listed after install" >&2; exit 1; }
    # Every path the package labels, looked up the way restorecon and
    # systemd do it: class, path, expected type.
    bad=0
    while read -r class path want; do
      got="$(matchpathcon -n -f /etc/selinux/targeted/contexts/files/file_contexts -m "${class}" "${path}" | cut -d: -f3)"
      if [ "${got}" = "${want}" ]; then echo "ok    ${path} ${got}"
      else echo "WRONG ${path}: ${got:-no label}, expected ${want}" >&2; bad=1; fi
    done <<LABELS
file /usr/bin/pagespeed-optimizer pagespeed_exec_t
dir /var/cache/pagespeed-optimizer pagespeed_cache_t
file /var/cache/pagespeed-optimizer/v4/cache pagespeed_cache_t
dir /run/pagespeed-optimizer pagespeed_runtime_t
sock_file /run/pagespeed-optimizer/api.sock pagespeed_runtime_t
sock_file /run/pagespeed-optimizer/notify.sock.mgmt pagespeed_runtime_t
sock_file /run/pagespeed-optimizer/notify.sock pagespeed_notify_t
sock_file /run/pagespeed-optimizer/notify.sock.health pagespeed_notify_t
LABELS
    [ "${bad}" = 0 ] || exit 4
    echo "pagespeed-optimizer loads; every path has its label"' || rc=$?

  case "${rc}" in
    0) echo "PASS: the policy module built in ${builder} loads on ${target} and labels every path" ;;
    3) echo "::error::could not install the SELinux tools in ${target}" >&2; return 1 ;;
    4) echo "::error::the policy module built in ${builder} loads on ${target}, but gives a path the wrong label; on an enforcing host the optimizer daemon cannot use it" >&2; return 1 ;;
    *) echo "::error::the policy module built in ${builder} does not load on ${target}; hosts of that release would install the package without it" >&2; return 1 ;;
  esac
}

# Every pair runs, also after one failed, so one run shows them all.
failed=0
for i in "${!PAIRS[@]}"; do
  read -r builder target <<<"${PAIRS[$i]}"
  check_pair "${builder}" "${target}" "${WORK}/${i}" || failed=1
done
exit "${failed}"
