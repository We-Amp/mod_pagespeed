#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
# Container entry point for run_module_check.sh: the optimizer worker and nginx
# with the module under test, in front of the application on port 8100 that
# csp_nonce_module_test.mjs starts. One server per configuration:
#   8080  the core filters and the three that add their scripts by nonce
#   8081  the same, with stored pages answered to every visitor
#   8082  as 8080, with the other filters that add scripts to a page as well
set -e
mkdir -p /tmp/ps/state /tmp/ps/volume /tmp/ps/cache
export LD_LIBRARY_PATH=/build
/build/factory_worker --cache-dir /tmp/ps/volume \
  --socket /tmp/ps/state/notify.sock --cache-size 536870912 --html-mode full \
  --agent-optimize --log-level info > /logs/worker.log 2>&1 &
for _ in $(seq 1 100); do
  [ -S /tmp/ps/state/notify.sock ] && break
  sleep 0.1
done
[ -S /tmp/ps/state/notify.sock ]

server() { # port, extra directives
  cat <<CONF
    server {
        listen $1;
        server_name localhost;
        pagespeed on;
        pagespeed RewriteLevel CoreFilters;
        pagespeed EnableFilters add_instrumentation,insert_speculation_rules,prioritize_critical_images;
        pagespeed CriticalImagesBeaconEnabled true;
        pagespeed DaemonSocketPath /tmp/ps/state/notify.sock;
        pagespeed DaemonVolumePath /tmp/ps/volume/cache;
        $2
        location / {
            proxy_pass http://127.0.0.1:8100;
            proxy_set_header Host \$http_host;
        }
        location ~ "\.pagespeed\.([a-z]\.)?[a-z]{2}\.[^.]{10}\.[^.]+" { add_header "" ""; }
        location ~ "^/pagespeed_static/" { }
        location ~ "^/ngx_pagespeed_beacon\$" { }
    }
CONF
}
cat > /tmp/ps/nginx.conf <<CONF
load_module /build/ngx_pagespeed_module.so;
# The user the optimizer worker runs as: it owns the volume.
user $(id -un) $(id -gn);
worker_processes 1;
pid /tmp/ps/nginx.pid;
error_log /logs/error.log info;
events { }
http {
    log_format visits '\$server_port \$request_method \$status \$request_uri \$request_body';
    access_log /logs/access.log visits;
    client_body_temp_path /tmp/ps/body;
    proxy_temp_path /tmp/ps/proxy;
    fastcgi_temp_path /tmp/ps/fastcgi;
    uwsgi_temp_path /tmp/ps/uwsgi;
    scgi_temp_path /tmp/ps/scgi;
    pagespeed FileCachePath /tmp/ps/cache;
    pagespeed Statistics on;
    pagespeed StatisticsPath /pagespeed_statistics;
    pagespeed GlobalStatisticsPath /pagespeed_global_statistics;
$(server 8080 "")
$(server 8081 "pagespeed AgentOptimize on; pagespeed DaemonHtmlCache serve-cached-html; pagespeed DaemonHtmlCacheServeScope all;")
$(server 8082 "pagespeed EnableFilters lazyload_images,defer_javascript,inline_preview_images,prioritize_critical_css,dedup_inlined_images,responsive_images;")
}
CONF
exec "${NGINX_BINARY:-/usr/local/src/nginx/objs/nginx}" -p /tmp/ps -e /logs/error.log \
  -c /tmp/ps/nginx.conf -g 'daemon off;'
