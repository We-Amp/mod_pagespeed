#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
#
# Compile the optimizer daemon's SELinux policy module
# (pagespeed-optimizer.te + pagespeed-optimizer.fc beside this script) into
# <outdir>/pagespeed-optimizer.pp with the build host's SELinux devel
# Makefile. The one recipe for the module: install/rpm/build.sh ships its
# output, and tools/ci/check_selinux_policy_loads.sh checks that the same
# output loads and labels the daemon's files on EL8, EL9 and EL10.
#
# The compile needs the SELinux devel Makefile: selinux-policy-devel (rpm
# family) / selinux-policy-dev (deb family). Not every package builder
# carries it, so it is installed on demand rather than depending on image
# content.
#
# Usage: install/rpm/selinux/build_policy.sh <outdir>
set -euo pipefail

if [ $# -ne 1 ] || [ -z "$1" ]; then
  echo "usage: $0 <outdir>" >&2
  exit 2
fi
OUTDIR="$1"
SRCDIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ ! -f /usr/share/selinux/devel/Makefile ]; then
  echo "SELinux devel Makefile missing - installing the policy-devel package"
  if command -v apt-get >/dev/null 2>&1; then
    apt-get install -y selinux-policy-dev >/dev/null
  elif command -v dnf >/dev/null 2>&1; then
    dnf install -y --setopt=install_weak_deps=False selinux-policy-devel >/dev/null
  fi
fi

install -m 755 -d "${OUTDIR}"
cp "${SRCDIR}/pagespeed-optimizer.te" "${SRCDIR}/pagespeed-optimizer.fc" \
  "${OUTDIR}/"
( cd "${OUTDIR}" && \
  make -s -f /usr/share/selinux/devel/Makefile pagespeed-optimizer.pp )
