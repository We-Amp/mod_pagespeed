# shellcheck shell=bash
#
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# google_1_13.sh -- the move from the archived 1.13.35.2 release to the version
# under test. Sourced by run_upgrade_test.sh for --baseline google-1.13, after
# it has fetched the packages and booted the container; uses its helpers.
#
# The commands in the guide_* functions are the ones of
#   https://modpagespeed.com/docs/migrate-from-google-mod-pagespeed/
# word for word, and run in the container as printed. Change them only together
# with that page. Two things around them differ from what a reader does:
#   - install.sh sets up the public repository, which does not have a candidate
#     yet. That line is replaced by a script that adds a repository with the
#     packages under test.
#   - the questions of apt, dpkg and dnf get the answers the page gives (yes, and
#     keep your own configuration file) from their configuration files.
#
# Where the old software comes from, on every run (nothing is stored):
#   - Apache: Google's download of the last package, pinned by sha256.
#   - nginx: there never was a package. The module is built from our ngx_pagespeed
#     repository at a fixed commit, with Google's download of the library, pinned
#     by sha256, against the distribution's nginx source.

GOOGLE_VERSION="1.13.35.2"
GOOGLE_DL="${GOOGLE_DL:-https://dl-ssl.google.com}"   # another address: to test a failing download
GOOGLE_DEB_SHA256="14de0b868f4da98bdfdf9cd8e2c12e3abc2a93029168ea27bfb3eb5ea158e3a5"
GOOGLE_RPM_SHA256="2d0f0c38ee4b1fa91714d39b7bca2bb03ed3e581fef271cb062ef10ce2b27aa3"
GOOGLE_PSOL_SHA256="df3ba3c8fc54e13845d0a1daa7a6e3d983126c23912851bbf8ba35be646a434f"
GOOGLE_NGX_REPO="https://github.com/We-Amp/ngx_pagespeed.git"
GOOGLE_NGX_COMMIT="2e202e5c8decb1ad00dc75d2762606bacea8bdbf"
# Built on the previous Ubuntu LTS: it has the same nginx version, and a module
# built with a glibc from 2.34 on does not load (pthread_mutex_consistent_np).
GOOGLE_NGX_BUILD_IMAGE="ubuntu:20.04"
GUIDE_MD="https://modpagespeed.com/docs/migrate-from-google-mod-pagespeed.md"
OLD_CACHED_URL=""

# ---------------------------------------------------------------------------
# The guide's blocks, word for word
# ---------------------------------------------------------------------------
guide_apache_deb_steps() { cat <<'GUIDE'
# 1. Find directives that .htaccess files no longer accept; stop if there are any
sudo grep -RniE --include=.htaccess \
  '^[[:space:]]*ModPagespeed(MapOriginDomain|MapProxyDomain|CustomFetchHeader|ExperimentSpec.*alternate_origin_domain)' \
  /var/www; [ $? -eq 1 ] &&
# 2. Disable the archived package's apt source
if [ -f /etc/apt/sources.list.d/mod-pagespeed.list ]; then
  sudo mv /etc/apt/sources.list.d/mod-pagespeed.list /etc/apt/sources.list.d/mod-pagespeed.list.disabled
fi &&
sudo truncate -s 0 /etc/default/mod-pagespeed &&
# 3. Add the signed repository
curl -fsSL https://packages.modpagespeed.com/install.sh | sudo sh &&
# 4. Swap the packages in one run
sudo apt-get install mod-pagespeed mod-pagespeed-stable- &&
# 5. Check the configuration, then restart
sudo apache2ctl configtest && sudo systemctl restart apache2 &&
# 6. Remove what the archived package left behind
sudo apt-get purge mod-pagespeed-stable
GUIDE
}
guide_apache_deb_rollback() { cat <<'GUIDE'
sudo apt-get purge mod-pagespeed pagespeed-optimizer &&
sudo truncate -s 0 /etc/default/mod-pagespeed &&
sudo apt-get install ~/mod-pagespeed-stable_current_amd64.deb &&
sudo cp ~/pagespeed.conf.google /etc/apache2/mods-available/pagespeed.conf &&
sudo apache2ctl configtest && sudo systemctl restart apache2
GUIDE
}
guide_apache_rpm_steps() { cat <<'GUIDE'
# Find directives that .htaccess files no longer accept; stop if there are any
sudo grep -RniE --include=.htaccess \
  '^[[:space:]]*ModPagespeed(MapOriginDomain|MapProxyDomain|CustomFetchHeader|ExperimentSpec.*alternate_origin_domain)' \
  /var/www; [ $? -eq 1 ] &&
# Add the signed repository, swap the packages, check and restart
curl -fsSL https://packages.modpagespeed.com/install.sh | sudo sh &&
sudo dnf swap mod-pagespeed-stable mod-pagespeed &&
sudo sed -i 's/mod_pagespeed_ap24\.so/mod_pagespeed.so/' /etc/httpd/conf.d/pagespeed.conf &&
sudo apachectl configtest && sudo systemctl restart httpd
GUIDE
}
guide_apache_rpm_rollback() { cat <<'GUIDE'
sudo truncate -s 0 /etc/default/mod-pagespeed &&
sudo dnf swap mod-pagespeed ~/mod-pagespeed-stable_current_x86_64.rpm &&
sudo cp ~/pagespeed.conf.google /etc/httpd/conf.d/pagespeed.conf &&
sudo rm -f /etc/httpd/conf.d/pagespeed.conf.rpmnew &&
sudo apachectl configtest && sudo systemctl restart httpd
GUIDE
}
guide_nginx_before() { cat <<'GUIDE'
for d in /usr/lib/nginx/modules /usr/lib64/nginx/modules; do
  if [ -f "$d/ngx_pagespeed_module.so" ]; then
    sudo cp "$d/ngx_pagespeed_module.so" "$d/ngx_pagespeed_module.so.bak"
  fi
done
sudo grep -Rns '^[[:space:]]*load_module.*pagespeed' /etc/nginx | tee ~/ngx_pagespeed-load_module.txt
GUIDE
}
guide_nginx_take_out() { cat <<'GUIDE'
sudo sed -i '/^[[:space:]]*load_module[[:space:]].*ngx_pagespeed[^;]*\.so[^;]*;/d' /etc/nginx/nginx.conf &&
sudo grep -RnsE '^[[:space:]]*(pagespeed[[:space:]]|load_module.*pagespeed)' /etc/nginx
GUIDE
}
guide_nginx_steps() { cat <<'GUIDE'
curl -fsSL https://packages.modpagespeed.com/install.sh | sudo sh &&
if command -v apt-get >/dev/null; then
  sudo apt-get install nginx-module-pagespeed
else
  sudo dnf install nginx-module-pagespeed
fi &&
# remove your own load_module line from nginx.conf; the package loads the module
sudo sed -i '/^[[:space:]]*load_module[[:space:]].*ngx_pagespeed[^;]*\.so[^;]*;/d' /etc/nginx/nginx.conf &&
sudo grep -Rns '^[[:space:]]*load_module.*pagespeed' /etc/nginx /usr/share/nginx/modules &&
sudo nginx -t && sudo systemctl restart nginx
GUIDE
}
guide_nginx_rollback() { cat <<'GUIDE'
if command -v apt-get >/dev/null; then
  sudo apt-get purge nginx-module-pagespeed pagespeed-optimizer
else
  sudo dnf remove nginx-module-pagespeed pagespeed-optimizer
fi &&
restored=yes &&
for d in /usr/lib/nginx/modules /usr/lib64/nginx/modules; do
  if [ -f "$d/ngx_pagespeed_module.so.bak" ]; then
    sudo cp "$d/ngx_pagespeed_module.so.bak" "$d/ngx_pagespeed_module.so" || restored=no
  fi
done && [ "$restored" = yes ] &&
# put back the load_module line the migration removed from nginx.conf
line="$(sed -n 's|^/etc/nginx/nginx\.conf:[0-9]*:[[:space:]]*||p' ~/ngx_pagespeed-load_module.txt | head -n 1)" &&
if [ -n "$line" ] && ! sudo grep -qxF "$line" /etc/nginx/nginx.conf; then
  sudo sed -i "1i $line" /etc/nginx/nginx.conf
fi &&
sudo nginx -t && sudo systemctl restart nginx
GUIDE
}

# ---------------------------------------------------------------------------
# sudo in the container
# ---------------------------------------------------------------------------
# The guide's commands go through sudo. Where that is refused, the later checks
# say something about this container and nothing about the upgrade.
#
# AlmaLinux and Rocky Linux ship /etc/shadow with mode 000. sudo then depends on
# a helper, unix_chkpwd, that may read the file whatever its mode is. When sudo
# is refused with that mode, the test container gets mode 400. That works around
# the machine that runs the test. It is no step for a reader of the guide, and
# no fault of the packages. What the host says about the helper is printed, so
# that the log shows the cause.

# The host's kernel log, or a failure when it cannot be read.
google_host_kernel_log() { dmesg 2>/dev/null || sudo -n dmesg 2>/dev/null; }

google_host_profiles() {
  cat /sys/kernel/security/apparmor/profiles 2>/dev/null || sudo -n cat /sys/kernel/security/apparmor/profiles 2>/dev/null
}

google_check_sudo() {
  local mode refused=0 seen="" log="$WORK/logs/sudo.log"
  mkdir -p "$WORK/host"   # not in logs: a failed job uploads that directory
  step "sudo in the container"
  mode="$(in_ctr "stat -c %a /etc/shadow" || true)"
  note "mode of /etc/shadow in the image: ${mode:-unknown}"
  google_host_kernel_log >"$WORK/host/kernel-before.log" || true
  if in_ctr "sudo -n true" >"$log" 2>&1; then
    pass "sudo works with that mode"
  else
    refused=1
    note "sudo is refused with that mode:"
    sed 's/^/  /' "$log"
  fi

  # Nothing here fails the run: it may not be readable, and then says so.
  note "AppArmor on the host: $(cat /sys/module/apparmor/parameters/enabled 2>/dev/null || echo "not readable")"
  if google_host_profiles >"$WORK/host/host-profiles.log"; then
    if grep chkpwd "$WORK/host/host-profiles.log" >"$log"; then
      note "the host's profile for unix_chkpwd: $(tr '\n' ' ' <"$log")"
    else
      note "the host has no profile for unix_chkpwd"
    fi
  else
    note "the host's AppArmor profiles are not readable"
  fi
  [[ "$refused" -eq 1 ]] || return 0
  if google_host_kernel_log >"$WORK/host/kernel-after.log"; then
    if grep -vxFf "$WORK/host/kernel-before.log" "$WORK/host/kernel-after.log" | grep DENIED | grep unix_chkpwd >"$log"; then
      seen=1
      note "the host denied this to unix_chkpwd during that sudo:"
      head -5 "$log" | sed 's/^/  /'
    else
      note "the host's kernel log has no denial for unix_chkpwd during that sudo"
    fi
  else
    note "the host's kernel log is not readable"
  fi
  if [[ -n "$seen" ]]; then
    note "likely cause: the AppArmor profile of the host"
  else
    note "cause NOT shown: nothing above proves that AppArmor on the host refuses sudo"
  fi

  if [[ "$mode" == 0 ]]; then
    in_ctr "chmod 400 /etc/shadow" || true
    if in_ctr "sudo -n true" >"$log" 2>&1; then
      pass "sudo works with mode 400 for /etc/shadow, set in this test container only"
      return 0
    fi
    sed 's/^/  /' "$log"
  fi
  die "sudo does not work in the test container, so the guide's steps cannot run here; this says nothing about the upgrade"
}

# run_guide <function> <log name>: runs one block of the guide in the container.
# The answers to its questions come from google_answers.
run_guide() {
  local text
  text="$("$1")"
  text="${text//curl -fsSL https:\/\/packages.modpagespeed.com\/install.sh | sudo sh/sh /root/add-repository.sh}"
  printf '%s\n' "$text" | docker exec -i "$CTR" sh -c 'cat > /root/guide-block.sh'
  in_ctr "cd /root && HOME=/root bash /root/guide-block.sh" >"$WORK/logs/$2.log" 2>&1
}

# A note, never a failure: the page changes in another repository, and a pull
# request here must not go red because of it.
google_compare_guide() {
  local f missing=""
  if ! curl -fsSL --max-time 30 "$GUIDE_MD" -o "$WORK/guide.md"; then
    note "could not read ${GUIDE_MD}; the commands here were not compared with it"
    return 0
  fi
  for f in "$@"; do
    "$f" >"$WORK/guide-block"
    python3 - "$WORK/guide.md" "$WORK/guide-block" <<'PY' || missing="${missing} ${f}"
import sys
# Without the outer spaces of each line: the page has blocks inside lists.
page, block = ("\n".join(l.strip() for l in open(p, encoding="utf-8")) for p in sys.argv[1:])
sys.exit(0 if block.strip() in page else 1)
PY
  done
  if [[ -z "$missing" ]]; then
    note "the commands here are the ones on ${GUIDE_MD}"
  else
    note "these commands differ from ${GUIDE_MD}; update one of the two:${missing}"
  fi
}

google_answers() {
  if [[ "$FAMILY" == deb ]]; then
    in_ctr "printf '%s\n' 'APT::Get::Assume-Yes \"true\";' 'Dpkg::Options { \"--force-confdef\"; \"--force-confold\"; };' > /etc/apt/apt.conf.d/90upgrade-rehearsal"
  else
    in_ctr "echo assumeyes=True >> /etc/dnf/dnf.conf"
  fi
}

# The packages under test as a repository, added at the point where install.sh is.
google_candidate_repo() {
  if [[ "$FAMILY" == deb ]]; then
    in_ctr "mkdir -p /srv/candidate && cp /pkgs/*.deb /srv/candidate/ && cd /srv/candidate && dpkg-scanpackages -m . > Packages &&
            printf '%s\n' \"echo 'deb [trusted=yes] file:/srv/candidate ./' > /etc/apt/sources.list.d/candidate.list\" 'apt-get update -qq' > /root/add-repository.sh"
  else
    in_ctr "mkdir -p /srv/candidate && cp /pkgs/*.rpm /srv/candidate/ && createrepo_c -q /srv/candidate &&
            printf '%s\n' '[candidate]' 'name=candidate' 'baseurl=file:///srv/candidate' 'gpgcheck=0' > /root/candidate.repo &&
            echo 'cp /root/candidate.repo /etc/yum.repos.d/' > /root/add-repository.sh"
  fi >"$WORK/logs/candidate-repo.log" 2>&1 \
    || { tail -20 "$WORK/logs/candidate-repo.log"; die "cannot make a repository of the packages under test"; }
}

# ---------------------------------------------------------------------------
# The old software
# ---------------------------------------------------------------------------
# google_download <url> <sha256> <file on the host>
# A file that cannot be fetched is not a fault of the change under test: with
# --allow-missing-download the run then ends here, says NOT RUN and is green.
# A file with another checksum is always an error.
google_download() {
  local msg
  if ! curl -fsSL --connect-timeout 20 --max-time 300 --retry 5 --retry-all-errors --retry-delay 5 -o "$3" "$1"; then
    msg="cannot download $1 (the guide's rollback needs this download too)"
    [[ "$ALLOW_MISSING_DOWNLOAD" -eq 1 ]] || die "$msg"
    msg="NOT RUN: the upgrade from ${GOOGLE_VERSION} on ${DISTRO} (${SERVER}): ${msg}"
    echo "::warning title=NOT RUN::${msg}"
    if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then echo "${msg}" >>"$GITHUB_STEP_SUMMARY"; fi
    exit 0
  fi
  [[ "$(sha256sum "$3" | cut -d' ' -f1)" == "$2" ]] || die "$1 is not the ${GOOGLE_VERSION} file this test knows (sha256)"
}

google_build_nginx_module() {
  step "building ngx_pagespeed ${GOOGLE_VERSION} on ${GOOGLE_NGX_BUILD_IMAGE}"
  google_download "${GOOGLE_DL}/dl/page-speed/psol/${GOOGLE_VERSION}-x64.tar.gz" "$GOOGLE_PSOL_SHA256" "$WORK/old/psol.tar.gz"
  docker run --rm --platform "$PLATFORM" -v "$WORK/old:/old" -e NGX_REPO="$GOOGLE_NGX_REPO" -e NGX_COMMIT="$GOOGLE_NGX_COMMIT" \
    "$GOOGLE_NGX_BUILD_IMAGE" bash -c '
      set -e
      export DEBIAN_FRONTEND=noninteractive
      sed -n "s/^\(# \)\{0,1\}deb-src /deb-src /p; s/^deb /deb-src /p" /etc/apt/sources.list | sort -u > /etc/apt/sources.list.d/src.list
      apt-get -qq update
      apt-get -qq -y install --no-install-recommends build-essential dpkg-dev git ca-certificates uuid-dev libssl-dev libpcre3-dev zlib1g-dev
      mkdir /b && cd /b
      apt-get -qq source nginx
      git init -q ngx_pagespeed && cd ngx_pagespeed
      git fetch -q --depth 1 "$NGX_REPO" "$NGX_COMMIT" && git checkout -q FETCH_HEAD
      tar -xzf /old/psol.tar.gz
      cd /b/nginx-*/
      ./configure --with-compat --with-threads --with-http_ssl_module --with-http_v2_module --with-http_realip_module \
        --with-cc-opt=-Wno-error --add-dynamic-module=/b/ngx_pagespeed
      make -j"$(nproc)" modules
      install -m 0644 objs/ngx_pagespeed.so /old/ngx_pagespeed.so
    ' >"$WORK/logs/build-old-module.log" 2>&1 \
    || { tail -30 "$WORK/logs/build-old-module.log"; die "ngx_pagespeed ${GOOGLE_VERSION} does not build"; }
  pass "ngx_pagespeed ${GOOGLE_VERSION} built: $(stat -c %s "$WORK/old/ngx_pagespeed.so") bytes"
}

# The settings an old site has, with names that are retired today.
google_options() { # google_options <directive prefix> <end of line>
  local p="$1" e="$2"
  printf '%s\n' \
    "${p}RewriteLevel CoreFilters${e}" \
    "${p}EnableFilters collapse_whitespace,remove_comments,insert_ga${e}" \
    "${p}AnalyticsID UA-12345-1${e}" \
    "${p}Disallow \"*/untouched/*\"${e}" \
    "${p}FileCacheSizeKb 204800${e}" \
    "${p}FileCacheInodeLimit 500000${e}" \
    "${p}FileCacheCleanIntervalMs 3600000${e}" \
    "${p}ImageRecompressionQuality 75${e}" \
    "${p}Statistics on${e}" \
    "${p}EnableCachePurge on${e}"
}

google_fixture() {
  in_ctr "mkdir -p /var/www/html/untouched && cp /fixture/${IMAGE_NAME} /fixture/style.css /var/www/html/ &&
          cp /fixture/style.css /var/www/html/untouched/plain.css && rm -f /var/www/html/index.nginx-debian.html
          cat > /var/www/html/index.html <<'PAGE'
<!DOCTYPE html>
<html>
<head>
  <title>old site</title>
  <link rel=\"stylesheet\" href=\"/style.css\">
  <link rel=\"stylesheet\" href=\"/untouched/plain.css\">
</head>
<body>
  <!-- a comment to remove -->
  <img src=\"/${IMAGE_NAME}\" alt=\"puzzle\">
</body>
</html>
PAGE
          chmod -R a+rX /var/www/html"
}

google_install_nginx() {
  in_ctr "install -m 0644 /old/ngx_pagespeed.so /usr/lib/nginx/modules/ngx_pagespeed.so &&
          mkdir -p /var/ngx_pagespeed_cache && chown www-data /var/ngx_pagespeed_cache && rm -f /etc/nginx/sites-enabled/default &&
          sed -i -e 's/^worker_processes.*/worker_processes 2;/' -e '1i load_module modules/ngx_pagespeed.so;' /etc/nginx/nginx.conf"
  {
    printf 'pagespeed on;\npagespeed FileCachePath /var/ngx_pagespeed_cache;\n'
    google_options "pagespeed " ";"
    printf 'pagespeed AdminPath /pagespeed_admin;\nserver {\n  listen 80 default_server;\n  root /var/www/html;\n'
    printf '  location ~ "\\.pagespeed\\.([a-z]\\.)?[a-z]{2}\\.[^.]{10}\\.[^.]+" { add_header "" ""; }\n'
    printf '  location ^~ /pagespeed_admin { allow 127.0.0.1; deny all; }\n}\n'
  } | docker exec -i "$CTR" sh -c 'cat > /etc/nginx/conf.d/old-site.conf'
  in_ctr "nginx -t" >"$WORK/logs/old-nginx-t.log" 2>&1 || { cat "$WORK/logs/old-nginx-t.log"; die "nginx does not take the old module and settings"; }
}

google_install_apache() {
  local file sha
  if [[ "$FAMILY" == deb ]]; then
    file="mod-pagespeed-stable_current_amd64.deb" sha="$GOOGLE_DEB_SHA256"
  else
    file="mod-pagespeed-stable_current_x86_64.rpm" sha="$GOOGLE_RPM_SHA256"
  fi
  google_download "${GOOGLE_DL}/linux/direct/${file}" "$sha" "$WORK/old/${file}"
  if [[ "$FAMILY" == deb ]]; then
    in_ctr "cp /old/${file} /root/ && apt-get update -qq && apt-get install -y /root/${file}"
  else
    in_ctr "cp /old/${file} /root/ && dnf install -y /root/${file} && systemctl enable -q httpd"
  fi >"$WORK/logs/install-google.log" 2>&1 \
    || { tail -30 "$WORK/logs/install-google.log"; die "the archived package does not install on ${DISTRO}"; }
  { printf '\n# own settings\n<IfModule pagespeed_module>\n'; google_options "    ModPagespeed" ""; printf '</IfModule>\n'; } \
    | docker exec -i "$CTR" sh -c "cat >> ${MODULE_CONF}"
  in_ctr "cp -a ${MODULE_CONF} /root/pagespeed.conf.google"   # "Before you start"
  # .htaccess files are read, as on a site that has settings in them.
  in_ctr "printf '<Directory /var/www/html>\n    AllowOverride All\n</Directory>\n' > ${DROPIN_DIR}/old-site.conf"
  if [[ "$FAMILY" == deb ]]; then in_ctr "a2enconf -q old-site" >/dev/null; fi
  configtest || { in_ctr "$WEB_CTL -t" || true; die "Apache does not take the archived package's configuration"; }
}

# ---------------------------------------------------------------------------
# What the site does
# ---------------------------------------------------------------------------
# google_check_site <label> <version header>
google_check_site() {
  local label="$1" page url
  check "${label}: version header" "$2" "$(version_header http://localhost/index.html)"
  if fetch_until '-ge 1' 120 "curl -s http://localhost/index.html | grep -c '${IMAGE_NAME%.*}[^\"]*\\.pagespeed\\.'" >/dev/null; then
    pass "${label}: the page has an optimized image"
  else
    fail "${label}: no optimized image in the page within 120s"
  fi
  page="$(in_ctr "curl -s http://localhost/index.html" || true)"
  if [[ "$page" == *'href="/untouched/plain.css"'* ]]; then pass "${label}: Disallow holds"; else fail "${label}: Disallow does not hold"; fi
  if [[ "$page" != *"</html>"* ]]; then
    fail "${label}: no whole page, so nothing to say about remove_comments"
  elif [[ "$page" == *"a comment to remove"* ]]; then
    fail "${label}: remove_comments does nothing"
  else
    pass "${label}: remove_comments works"
  fi
  check "${label}: the admin page answers on the server" "200" \
    "$(in_ctr "curl -s -o /dev/null -w '%{http_code}' http://localhost/pagespeed_admin/" || true)"
  if [[ -z "$OLD_CACHED_URL" ]]; then
    url="$(printf '%s' "$page" | grep -oE "[^\"' ]*${IMAGE_NAME%.*}[^\"' ]*\.pagespeed\.[^\"' ]*" | head -1 || true)"
    [[ -n "$url" ]] || return 0
    OLD_CACHED_URL="http://localhost/${url##*/}"
  fi
  # Browsers and CDNs still ask for the addresses of the old pages.
  check "${label}: an image address from the first 1.13 page" "200" \
    "$(in_ctr "curl -s -o /dev/null -w '%{http_code}' '${OLD_CACHED_URL}'" || true)"
}

google_pkg_installed() { # google_pkg_installed <package>
  local v; v="$(pkg_version "$1")"
  [[ -n "$v" && "$v" != *"not installed"* ]]
}

google_forward() { # google_forward <label> <log name>
  step "$1: the guide's steps"
  local module=mod-pagespeed
  if [[ "$SERVER" == nginx ]]; then module=nginx-module-pagespeed; fi
  if run_guide "$GUIDE_STEPS" "$2"; then
    pass "$1: the guide's steps end without an error"
  else
    fail "$1: the guide's steps stop"
    tail -12 "$WORK/logs/$2.log" | sed 's/^/  /'
  fi
  case "$(pkg_version "$module")" in
    "${PKGV}"*) pass "$1: ${module} $(pkg_version "$module")" ;;
    *) fail "$1: ${module} is '$(pkg_version "$module")', not ${PKGV}" ;;
  esac
  google_server_can_start "$1"
  google_check_site "$1" on
  check "$1: the optimizer runs" "active" "$(in_ctr "systemctl is-active ${DAEMON_UNIT}" || true)"
}

# The page is up at this point even when the configuration is broken: the old
# process still runs. A restart is what a reboot or a log rotation will do.
google_server_can_start() {
  if [[ "$SERVER" == nginx ]]; then
    check "$1: load_module lines for PageSpeed" "1" \
      "$(in_ctr "cat /etc/nginx/nginx.conf /etc/nginx/modules-enabled/*.conf | grep -cE '^[[:space:]]*load_module.*pagespeed'" || true)"
  fi
  if restart_web; then
    pass "$1: ${WEB_UNIT} starts again"
  else
    fail "$1: ${WEB_UNIT} does not start again"
    in_ctr "journalctl -u ${WEB_UNIT} --no-pager -n 12" | sed 's/^/  /' || true
  fi
}

google_rollback() { # google_rollback <label> <log name>
  step "$1: the guide's rollback"
  local had_optimizer=0
  if google_pkg_installed pagespeed-optimizer; then had_optimizer=1; fi
  if run_guide "$GUIDE_ROLLBACK" "$2"; then
    pass "$1: the guide's rollback ends without an error"
  else
    fail "$1: the guide's rollback stops"
    tail -12 "$WORK/logs/$2.log" | sed 's/^/  /'
  fi
  if [[ "$had_optimizer" -eq 0 ]]; then
    fail "$1: pagespeed-optimizer was not installed before the rollback"
  elif google_pkg_installed pagespeed-optimizer; then
    fail "$1: pagespeed-optimizer $(pkg_version pagespeed-optimizer) is still installed"
  else
    pass "$1: the rollback removes pagespeed-optimizer"
  fi
  google_server_can_start "$1"
  google_check_site "$1" "${GOOGLE_VERSION}-0"
}

# The guide's first step must stop on a directive that .htaccess files no longer
# accept, and must name it: any other failure stops the steps too.
google_check_htaccess() {
  step "an .htaccess file with a directive that belongs in the server configuration"
  in_ctr "mkdir -p /var/www/html/app && echo 'ModPagespeedMapOriginDomain http://localhost http://static.example.com' > /var/www/html/app/.htaccess"
  if run_guide "$GUIDE_STEPS" htaccess; then
    fail "the guide's steps do not stop on it"
  elif grep -q '^/var/www/html/app/\.htaccess:1:ModPagespeedMapOriginDomain ' "$WORK/logs/htaccess.log"; then
    pass "the guide's steps name it and stop"
  else
    fail "the guide's steps stop, but not on it"
    tail -12 "$WORK/logs/htaccess.log" | sed 's/^/  /'
  fi
  in_ctr "rm -r /var/www/html/app"
}

# ---------------------------------------------------------------------------
# The two servers
# ---------------------------------------------------------------------------
google_apache() {
  if [[ "$FAMILY" == deb ]]; then
    GUIDE_STEPS=guide_apache_deb_steps GUIDE_ROLLBACK=guide_apache_deb_rollback
  else
    GUIDE_STEPS=guide_apache_rpm_steps GUIDE_ROLLBACK=guide_apache_rpm_rollback
  fi
  google_compare_guide "$GUIDE_STEPS" "$GUIDE_ROLLBACK"
  google_install_apache
  restart_web || die "Apache does not start with the archived package"
  google_check_site "before" "${GOOGLE_VERSION}-0"

  # First the repository: without it the steps would stop in any case.
  google_candidate_repo
  google_check_htaccess
  check "the archived package is still installed" "${GOOGLE_VERSION}" "$(pkg_version mod-pagespeed-stable | cut -d- -f1)"

  google_forward "forward" forward
  google_rollback "back" back
  google_forward "forward again" forward-again
}

google_nginx() {
  GUIDE_STEPS=guide_nginx_steps GUIDE_ROLLBACK=guide_nginx_rollback
  google_compare_guide guide_nginx_before guide_nginx_take_out "$GUIDE_STEPS" "$GUIDE_ROLLBACK"
  google_build_nginx_module
  google_install_nginx
  restart_web || die "nginx does not start with the old module"
  google_check_site "before" "${GOOGLE_VERSION}-0"
  google_candidate_repo

  # The file name the old source build makes.
  run_guide guide_nginx_before before || fail "the guide's backup stops"
  google_forward "forward" forward
  google_rollback "back" back

  # The other name: the package installs its module over this file.
  step "the old module as ngx_pagespeed_module.so"
  in_ctr "mv /usr/lib/nginx/modules/ngx_pagespeed.so /usr/lib/nginx/modules/ngx_pagespeed_module.so &&
          sed -i 's|^load_module modules/ngx_pagespeed\\.so;|load_module \"modules/ngx_pagespeed_module.so\";|' /etc/nginx/nginx.conf"
  restart_web || die "nginx does not start with the renamed old module"
  run_guide guide_nginx_before before-again || fail "the guide's backup stops"
  google_forward "forward again" forward-again
  google_rollback "back again" back-again

  # A distribution upgrade brings an nginx that refuses the old module. A file
  # that is no module stands in for that: nginx refuses to start in the same way.
  step "taking the old module out before a distribution upgrade"
  in_ctr "sed -i '/^load_module.*pagespeed/d' /etc/nginx/nginx.conf &&
          echo 'load_module modules/ngx_pagespeed_module.so;' > /etc/nginx/modules-enabled/60-old.conf"
  run_guide guide_nginx_take_out take-out || fail "the guide's list of PageSpeed lines is empty"
  if grep -q '^/etc/nginx/modules-enabled/60-old\.conf:1:' "$WORK/logs/take-out.log"; then
    pass "the list has the load_module line of another file"
  else
    fail "the list misses the load_module line in modules-enabled"
  fi
  in_ctr "echo x > /usr/lib/nginx/modules/ngx_pagespeed_module.so"
  if in_ctr "nginx -t" >"$WORK/logs/broken-module.log" 2>&1; then
    fail "nginx accepts a broken module: the next check says nothing"
  elif ! grep -q 'ngx_pagespeed_module\.so' "$WORK/logs/broken-module.log"; then
    fail "nginx refuses its configuration, but not for the broken module"
    sed 's/^/  /' "$WORK/logs/broken-module.log"
  fi
  # "Put a # before each line that the last command shows."
  cut -d: -f1,2 "$WORK/logs/take-out.log" | sort -u | docker exec -i "$CTR" sh -c \
    'while IFS=: read -r f n; do sed -i "${n}s/^/#/" "$f"; done'
  if restart_web; then
    pass "nginx starts without the old module"
  else
    fail "nginx does not start: something still loads the old module"
    in_ctr "nginx -t" 2>&1 | sed 's/^/  /' || true
  fi
  check "the page answers" "200" "$(in_ctr "curl -s -o /dev/null -w '%{http_code}' http://localhost/index.html" || true)"
  check "PageSpeed is out" "" "$(version_header http://localhost/index.html)"
}

google_1_13_run() {
  google_check_sudo
  google_answers
  google_fixture
  "google_${SERVER}"
  in_ctr "tail -60 ${ERROR_LOG}" >"$WORK/logs/error-log-tail.log" 2>&1 || true
  in_ctr "journalctl --no-pager -n 200 -u ${WEB_UNIT} -u ${DAEMON_UNIT}" >"$WORK/logs/journal.log" 2>&1 || true
  echo
  echo "=== ${DISTRO} (${ARCH}), ${SERVER}: ${PASSES} passed, ${FAILS} failed -- ${GOOGLE_VERSION} and ${RC}"
  if [[ "$FAILS" -gt 0 ]]; then
    echo "::error::upgrade rehearsal from ${GOOGLE_VERSION} FAILED on ${DISTRO} (${SERVER}): ${FAILS} check(s) -- see FAIL lines above"
    exit 1
  fi
  echo "upgrade rehearsal from ${GOOGLE_VERSION} PASSED on ${DISTRO} (${SERVER})"
}
