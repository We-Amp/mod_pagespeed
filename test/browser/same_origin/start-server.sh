#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
# Container entry point for run_module_check.sh: apache|nginx with the module
# (MODULE_SO, or the installed package's own when unset) and the optimizer, on
# port 443 with HTTP/2, in front of the application on port 8100 that
# ../same_origin_module_test.mjs starts. /tls holds cert.pem and key.pem.
set -e
SERVER=$1
getent group pagespeed >/dev/null || groupadd -r pagespeed
id pagespeed >/dev/null 2>&1 || useradd -r -g pagespeed -d /nonexistent -s /usr/sbin/nologin pagespeed
usermod -a -G pagespeed www-data
CACHE=/var/cache/pagespeed-optimizer/v4
SOCKET=/run/pagespeed-optimizer/notify.sock
mkdir -p /run/pagespeed-optimizer "$CACHE"
chown pagespeed:pagespeed /run/pagespeed-optimizer /var/cache/pagespeed-optimizer "$CACHE"
chmod 0750 /run/pagespeed-optimizer
chmod 2770 "$CACHE"
su -s /bin/sh pagespeed -c "umask 0007; /usr/bin/pagespeed-optimizer --cache-dir $CACHE --socket $SOCKET --cache-size 536870912 --log-level info > /tmp/worker.log 2>&1 &"
for _ in $(seq 1 100); do
  [ -S "$SOCKET" ] && break
  sleep 0.1
done
[ -S "$SOCKET" ]
if [ "$SERVER" = apache ]; then
  [ -z "${MODULE_SO:-}" ] || cp "$MODULE_SO" /usr/lib/apache2/modules/mod_pagespeed.so
  rm -f /etc/apache2/conf-enabled/pagespeed_daemon.conf
  a2enmod -q ssl http2 proxy proxy_http
  cat > /etc/apache2/sites-enabled/000-default.conf <<CONF
<VirtualHost *:443>
  Protocols h2 http/1.1
  SSLEngine on
  SSLCertificateFile /tls/cert.pem
  SSLCertificateKeyFile /tls/key.pem
  ModPagespeedDaemonSocketPath $SOCKET
  ModPagespeedDaemonVolumePath $CACHE/cache
  ProxyPreserveHost On
  ProxyPass / http://127.0.0.1:8100/
</VirtualHost>
CONF
  exec apache2ctl -D FOREGROUND
fi
[ -z "${MODULE_SO:-}" ] || cp "$MODULE_SO" /usr/lib/nginx/modules/ngx_pagespeed_module.so
mkdir -p /var/cache/ngx_pagespeed
chown www-data /var/cache/ngx_pagespeed
# "listen ... http2": the "http2 on" directive needs nginx 1.25.1.
cat > /etc/nginx/sites-enabled/default <<CONF
server {
    listen 443 ssl http2 default_server;
    ssl_certificate /tls/cert.pem;
    ssl_certificate_key /tls/key.pem;
    pagespeed on;
    pagespeed FileCachePath /var/cache/ngx_pagespeed;
    pagespeed DaemonSocketPath $SOCKET;
    pagespeed DaemonVolumePath $CACHE/cache;
    location / {
        proxy_pass http://127.0.0.1:8100;
        proxy_set_header Host \$http_host;
    }
}
CONF
exec nginx -g 'daemon off;'
