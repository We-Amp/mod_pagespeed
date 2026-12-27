#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# Self-test for tools/ci/systest_parts.sh with a stand-in for docker. That the
# parts run every test once is tested in
# test/system/pagespeed_test_framework/test_system_test_parts.py.
set -uo pipefail
PARTS="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/systest_parts.sh"
WORK="$(mktemp -d)"
trap 'rm -rf "${WORK}"' EXIT
fail=0
check() { # label expected actual
  if [ "$2" = "$3" ]; then echo "ok: $1"; else echo "FAIL: $1: expected [$2] got [$3]"; fail=1; fi
}

mkdir -p "${WORK}/bin"
# Logs its arguments on one line; a part prints its number and exits with
# RC_<k>, the check with RC_check. NO_IMAGE: the image is not on the machine, and
# pulling it fails when PULL_RC is set.
cat > "${WORK}/bin/docker" <<'EOF'
#!/usr/bin/env bash
echo "$*" | tr '\n' ' ' | sed 's/$/\n/' >> "${DOCKER_LOG}"
[ "$1 $2" = "image inspect" ] && [ -n "${NO_IMAGE:-}" ] && exit 1
[ "$1" = pull ] && exit "${PULL_RC:-0}"
[ "$1" = run ] || exit 0
name="$(printf '%s\n' "$@" | sed -n '/^--name$/{n;p;}')"
part="${name##*-}"
echo "output of ${part}"
rc="RC_${part#p}"
exit "${!rc:-0}"
EOF
# shellcheck disable=SC2016 # for the stand-in to expand
printf '#!/usr/bin/env bash\necho "${CPUS_STUB:-4}"\n' > "${WORK}/bin/nproc"
chmod +x "${WORK}/bin/"*
export PATH="${WORK}/bin:${PATH}" DOCKER_LOG="${WORK}/docker.log"
unset CI_SLOT_CPUS CI_SLOT_MEM_GB RUNNER_ENVIRONMENT PAGESPEED_DAEMON_LANE \
  PAGESPEED_SECONDARY_LANE OPTIMIZER_LANE_BUILD

count() { env "$@" bash "${PARTS}" count 2>&1; }
two="CPUs: 2 for part 1, 1.000 for each other"
check "a runner's share" "parts: 3; CPUs: 4 for part 1, 1.000 for each other; memory of each: 1706 MB" \
  "$(count CI_SLOT_CPUS=4 CI_SLOT_MEM_GB=5)"
check "a larger share"   "parts: 3; CPUs: 16 for part 1, 4.000 for each other; memory of each: 5461 MB" \
  "$(count CI_SLOT_CPUS=16 CI_SLOT_MEM_GB=16)"
check "two CPUs"         "parts: 2; ${two}; memory of each: 2560 MB" "$(count CI_SLOT_CPUS=2 CI_SLOT_MEM_GB=5)"
check "memory for two"   "parts: 2; CPUs: 4 for part 1, 2.000 for each other; memory of each: 2048 MB" \
  "$(count CI_SLOT_CPUS=4 CI_SLOT_MEM_GB=4)"
check "memory for none"  "parts: 1; CPUs: 4; memory of each: 1024 MB" "$(count CI_SLOT_CPUS=4 CI_SLOT_MEM_GB=1)"
check "no share"         "parts: 1; CPUs: all; memory of each: all MB" "$(count)"
check "no memory limit"  "parts: 1; CPUs: all; memory of each: all MB" "$(count CI_SLOT_CPUS=4)"
echo "MemTotal: 16777216 kB" > "${WORK}/meminfo"
check "hosted, 4 CPUs"   "parts: 3; CPUs: 4 for part 1, 1.000 for each other; memory of each: 4096 MB" \
  "$(count RUNNER_ENVIRONMENT=github-hosted MEMINFO="${WORK}/meminfo")"
check "hosted, 2 CPUs"   "parts: 2; ${two}; memory of each: 6144 MB" \
  "$(count RUNNER_ENVIRONMENT=github-hosted MEMINFO="${WORK}/meminfo" CPUS_STUB=2)"
count CI_SLOT_CPUS=x CI_SLOT_MEM_GB=5 >/dev/null && { echo "FAIL: a wrong share must fail"; fail=1; }

export RUNNER_TEMP="${WORK}/temp" GITHUB_WORKSPACE="${WORK}/tree" DOCKER_IMAGE=image \
  SYSTEST_DIAG_TAG=tag CI_SLOT_CPUS=4 CI_SLOT_MEM_GB=5
FRAMEWORK="${WORK}/tree/test/system/pagespeed_test_framework"
mkdir -p "${RUNNER_TEMP}" "${FRAMEWORK}"
touch "${FRAMEWORK}/system_test_parts.py"
parts() { : > "${DOCKER_LOG}"; out="$(env "${ENV[@]}" bash "${PARTS}" "$@" 2>&1)"; rc=$?; }
runs() { grep -c '^run .*'"$1" "${DOCKER_LOG}"; }
ENV=(A=)

parts run apache --without system/x.py
check "run"                       0 "${rc}"
check "three containers"          3 "$(runs 'PAGESPEED_SYSTEST_PART=[123]/3 ')"
check "part 1 with its limits"    1 "$(runs '--cpus=4 --memory=1706m --memory-swap=1706m .*PART=1/3 ')"
check "the others with theirs"    2 "$(runs '--cpus=1.000 --memory=1706m --memory-swap=1706m .*PART=[23]/3 ')"
check "each without the file"     3 "$(runs 'run_system_tests.sh --verbosity=2 automatic/ system/ .*--ignore=system/x.py')"
check "each with the plugin"      3 "$(runs '-p pagespeed_test_framework.system_test_parts')"
parts report apache --without system/x.py
check "report"                    0 "${rc}"
check "the logs, in order"        "output of p1 output of p2 output of p3 output of check" \
  "$(echo "${out}" | grep '^output' | tr '\n' ' ' | sed 's/ $//')"
check "the check"                 1 "$(runs 'system_test_parts --server apache --parts 3 --dir /systest-parts --ignore system/x.py automatic/ system/')"
check "an image that is here"     0 "$(grep -c '^pull ' "${DOCKER_LOG}")"
ENV=(NO_IMAGE=1); parts run apache
check "one pull for all parts"    "pull -q image" "$(grep '^pull ' "${DOCKER_LOG}" | sed 's/ *$//')"
check "before the parts"          3 "$(sed '1,/^pull /d' "${DOCKER_LOG}" | grep -c '^run ')"
ENV=(NO_IMAGE=1 PULL_RC=1); parts run apache
check "a failed pull"             1 "${rc}"
check "starts no part"            0 "$(runs '')"
parts report apache
check "its report"                1 "${rc}"
ENV=(A=); parts run apache
ENV=(RC_check=1); parts report apache
check "a failed check"            1 "${rc}"

ENV=(RC_2=1); parts run apache
check "a failed part"             1 "${rc}"
check "the others still ran"      3 "$(runs 'PAGESPEED_SYSTEST_PART')"
ENV=(A=); parts report apache
check "report of a failed part"   1 "${rc}"
check "names the part"            1 "$(echo "${out}" | grep -c '::error::part 2 of 3')"
echo 0 > "${RUNNER_TEMP}/systest-parts/part-2.rc"; parts report apache
check "report without failures"   0 "${rc}"
rm "${RUNNER_TEMP}/systest-parts/part-3.rc"; parts report apache
check "a part that did not end"   1 "${rc}"
rm -r "${RUNNER_TEMP}/systest-parts"; parts report apache
check "no run at all"             1 "${rc}"

ENV=(PAGESPEED_SECONDARY_LANE=require); parts run nginx
check "nginx has its own folder"  3 "$(runs 'run_nginx_tests.sh --verbosity=2 automatic/ system/ nginx/')"
parts report nginx
check "the skip list"             1 "$(runs '--skip-counts nginx/skip_counts.txt')"
ENV=(PAGESPEED_SECONDARY_LANE=require PAGESPEED_DAEMON_LANE=require); parts report nginx
check "not with the daemon lane"  0 "$(runs '--skip-counts')"

# The nginx parts share the checkout: part 1 makes a file and removes it, and
# part 2 leaves the file LITTER.
mv "${WORK}/bin/docker" "${WORK}/bin/docker-plain"
cat > "${WORK}/bin/docker" <<'EOF'
#!/usr/bin/env bash
case "$*" in
  *"_PART=1/"*) touch "${GITHUB_WORKSPACE}/passing"; sleep 1; rm "${GITHUB_WORKSPACE}/passing" ;;
  *"_PART=2/"*) [ -z "${LITTER:-}" ] || touch "${GITHUB_WORKSPACE}/${LITTER}" ;;
esac
exec docker-plain "$@"
EOF
chmod +x "${WORK}/bin/docker"
git -C "${WORK}/tree" init -q
ENV=(PAGESPEED_SECONDARY_LANE=require); parts run nginx
check "a file that did not stay"  0 "${rc}"
ENV=(PAGESPEED_SECONDARY_LANE=require LITTER=left); parts run nginx
check "a file that stayed"        1 "${rc}"
check "names it"                  1 "$(echo "${out}" | grep -c '?? left')"
rm "${WORK}/tree/left"
ENV=(PAGESPEED_SECONDARY_LANE=0 LITTER=left); parts run nginx
check "only with the servers"     0 "${rc}"
rm "${WORK}/tree/left"
mv "${WORK}/bin/docker-plain" "${WORK}/bin/docker"

rm "${FRAMEWORK}/system_test_parts.py"
ENV=(PAGESPEED_SECONDARY_LANE=require); parts run nginx
check "older than the skip list"  1 "$(runs 'PAGESPEED_SYSTEST_PART')"
check "runs without it"           0 "$(runs 'skip_counts')"
mkdir "${WORK}/tree/test/system/nginx"
touch "${WORK}/tree/test/system/nginx/skip_counts.txt"
parts run nginx
check "an older checkout"         1 "$(runs 'PAGESPEED_SKIP_COUNTS=.*-p pagespeed_test_framework.skip_counts')"
check "without the plugin"        0 "$(runs '-p pagespeed_test_framework.system_test_parts')"
check "without the limits"        0 "$(runs '--cpus')"
parts report nginx
check "its report"                0 "${rc}"
check "has no check"              0 "$(runs 'system_test_parts')"

parts clean
check "clean removes its own"     "tag-p1 tag-p2 tag-p3 tag-check" \
  "$(sed -n 's/^rm -f ci-systest-//p' "${DOCKER_LOG}" | sed 's/ *$//' | tr '\n' ' ' | sed 's/ $//')"
for args in "" "run" "run iis" "run apache --with x" "stop apache"; do
  # shellcheck disable=SC2086 # words
  parts ${args}
  check "usage: '${args}'" 2 "${rc}"
done
exit "${fail}"
