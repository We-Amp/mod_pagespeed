#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.
# Container entry point for run_module_check.sh: apache|nginx with the module
# (MODULE_SO, or the installed package's own when unset) at its default
# settings, with the optimizer as its systemd unit would start it when
# WORKER=1. /fixtures is the document root; the first word of a directory's
# name says how long its files may be cached.
set -e
SERVER=$1
getent group pagespeed >/dev/null || groupadd -r pagespeed
id pagespeed >/dev/null 2>&1 || useradd -r -g pagespeed -d /nonexistent -s /usr/sbin/nologin pagespeed
usermod -a -G pagespeed www-data
DAEMON=""
if [ "${WORKER:-0}" = 1 ]; then
  mkdir -p /run/pagespeed-optimizer /var/cache/pagespeed-optimizer/v4
  chown pagespeed:pagespeed /run/pagespeed-optimizer /var/cache/pagespeed-optimizer /var/cache/pagespeed-optimizer/v4
  chmod 0750 /run/pagespeed-optimizer
  chmod 2770 /var/cache/pagespeed-optimizer/v4
  rm -f /run/pagespeed-optimizer/notify.sock
  su -s /bin/sh pagespeed -c 'umask 0007; /usr/bin/pagespeed-optimizer --cache-dir /var/cache/pagespeed-optimizer/v4 --socket /run/pagespeed-optimizer/notify.sock --cache-size 536870912 --log-level info > /tmp/worker.log 2>&1 &'
  for _ in $(seq 1 100); do
    [ -S /run/pagespeed-optimizer/notify.sock ] && break
    sleep 0.1
  done
  DAEMON=yes
fi
if [ "$SERVER" = apache ]; then
  [ -z "${MODULE_SO:-}" ] || cp "$MODULE_SO" /usr/lib/apache2/modules/mod_pagespeed.so
  # The optimizer package's own configuration would turn it on for both runs.
  rm -f /etc/apache2/conf-enabled/pagespeed_daemon.conf
  a2enmod -q headers
  cat > /etc/apache2/conf-enabled/zz-integrity.conf <<CONF
${DAEMON:+ModPagespeedDaemonSocketPath /run/pagespeed-optimizer/notify.sock}
${DAEMON:+ModPagespeedDaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache}
<Directory /fixtures>
  Require all granted
</Directory>
<LocationMatch "^/month-.*\.(css|js)$">
  Header set Cache-Control "max-age=2592000"
</LocationMatch>
<LocationMatch "^/year-.*\.(css|js)$">
  Header set Cache-Control "max-age=31536000"
</LocationMatch>
CONF
  sed -i 's#DocumentRoot .*#DocumentRoot /fixtures#' /etc/apache2/sites-enabled/000-default.conf
  exec apache2ctl -D FOREGROUND
fi
[ -z "${MODULE_SO:-}" ] || cp "$MODULE_SO" /usr/lib/nginx/modules/ngx_pagespeed_module.so
mkdir -p /var/cache/ngx_pagespeed
chown www-data /var/cache/ngx_pagespeed
cat > /etc/nginx/sites-enabled/default <<CONF
map \$uri \$fixture_cache_control {
    ~^/month-.*\.(css|js)$ "max-age=2592000";
    ~^/year-.*\.(css|js)$ "max-age=31536000";
}
server {
    listen 80 default_server;
    root /fixtures;
    pagespeed on;
    pagespeed FileCachePath /var/cache/ngx_pagespeed;
    ${DAEMON:+pagespeed DaemonSocketPath /run/pagespeed-optimizer/notify.sock;}
    ${DAEMON:+pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;}
    add_header Cache-Control \$fixture_cache_control;
}
CONF
exec nginx -g 'daemon off;'
