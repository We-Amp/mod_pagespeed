#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Test for the --images mode of tools/sbom/dep-scan.sh: it must fail when it
# scanned no image. Fake `syft`, `grype` and `docker` on PATH; no network, no
# container.
#
# Run: tools/ci/test_dep_scan_images.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPT="${HERE}/../sbom/dep-scan.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT

BIN="${WORK}/bin"
mkdir -p "${BIN}"
syft_pin="$(sed -n 's/^SYFT_PIN="\([^"]*\)".*/\1/p' "${SCRIPT}")"
grype_pin="$(sed -n 's/^GRYPE_PIN="\([^"]*\)".*/\1/p' "${SCRIPT}")"
cat > "${BIN}/syft" <<SYFT
#!/usr/bin/env bash
[ "\$1" = version ] && { echo "Version: ${syft_pin}"; exit 0; }
for a in "\$@"; do
  case "\$a" in spdx-json=*) echo '{"packages":[{},{}]}' > "\${a#spdx-json=}" ;; esac
done
SYFT
cat > "${BIN}/grype" <<GRYPE
#!/usr/bin/env bash
[ "\$1" = version ] && { echo "Version: ${grype_pin}"; exit 0; }
echo '{"matches":[]}'
GRYPE
# `docker image inspect <image>` succeeds for the images in FAKE_IMAGES.
cat > "${BIN}/docker" <<'DOCKER'
#!/usr/bin/env bash
[ "$1 $2" = "image inspect" ] || exit 1
case " ${FAKE_IMAGES:-} " in *" $3 "*) exit 0 ;; esac
exit 1
DOCKER
chmod +x "${BIN}"/*

fails=0
# expect <name> <exit code> <images that exist> <dep-scan.sh argument...>
expect() {
  local name="$1" want="$2" images="$3" rc=0
  shift 3
  FAKE_IMAGES="${images}" OUT_DIR="${WORK}/out" PATH="${BIN}:${PATH}" \
    bash "${SCRIPT}" "$@" >"${WORK}/log" 2>&1 || rc=$?
  if [ "${rc}" -eq "${want}" ]; then
    echo "ok   ${name}"
  else
    echo "FAIL ${name}: exit ${rc}, expected ${want}"
    sed 's/^/     /' "${WORK}/log"
    fails=$((fails + 1))
  fi
}

expect "no image exists" 4 "" --images
expect "no image exists, blocking" 4 "" --images --fail-on medium
expect "one image exists" 0 "mps-smoke-nginx:latest" --images
expect "images not asked for" 0 ""
expect "images outside --surfaces" 0 "" --images --surfaces npm

[ "${fails}" -eq 0 ] || { echo "FAILED: ${fails} case(s)"; exit 1; }
echo "PASS"
