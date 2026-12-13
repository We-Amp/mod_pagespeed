#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

# Live smoke for requests with more header lines than the module keeps
# (Headers::kMaxHeaders), against a RUNNING nginx loading
# ngx_pagespeed_module.so in front of an nginx origin, in-place optimization
# at its defaults:
#
#   a response that needs Authorization, requested with more header lines
#   than the module keeps, is not stored: a later request without
#   Authorization still gets the origin's 401
#
#   a response to such a request that carries a cookie gets no shared-cache
#   lifetime (s-maxage), while the same response to a plain request does
#
# nginx 1.29.8 and later limit the number of request header lines
# (max_headers); the front server raises that limit so the requests reach the
# module.  Older nginx has no such limit and no such directive.
#
# REPRODUCE (inside the pagespeed1.1-dev container, repo mounted at /workspace):
#   bazel build --config=ci //pagespeed/nginx:ngx_pagespeed_module.so
#   bash test/system/nginx/header_count_cap_smoke.sh
#
# Override the artifact locations with MOD=, NGINX=, PORT=, PORT_ORIGIN= if
# needed.
set -euo pipefail

WORKSPACE="${WORKSPACE:-/workspace}"
MOD="${MOD:-$WORKSPACE/bazel-bin/pagespeed/nginx/ngx_pagespeed_module.so}"
NGINX="${NGINX:-/usr/local/src/nginx/objs/nginx}"
PORT="${PORT:-8996}"
PORT_ORIGIN="${PORT_ORIGIN:-8995}"
BASE="${BASE:-/tmp/header_count_cap_smoke}"
# More than the module keeps (1000), counting the lines curl adds itself.
FILLER_LINES="${FILLER_LINES:-1000}"

for f in "$MOD" "$NGINX"; do
  [ -f "$f" ] || { echo "MISSING: $f (build it first)"; exit 2; }
done

NGINX_RUN() { env -u NGINX "$NGINX" "$@"; }

# max_headers exists from nginx 1.29.8 on.
version=$(NGINX_RUN -v 2>&1 | sed -n 's|.*nginx/\([0-9.]*\).*|\1|p')
MAX_HEADERS=""
if [ "$(printf '%s\n1.29.8\n' "$version" | sort -V | head -1)" = "1.29.8" ]; then
  MAX_HEADERS="max_headers 100000;"
fi
echo "nginx $version${MAX_HEADERS:+ (raising max_headers)}"

rm -rf "$BASE"
mkdir -p "$BASE"/{logs,cache,client_body_temp,proxy_temp,fastcgi_temp,uwsgi_temp,scgi_temp}

cat > "$BASE/nginx.conf" <<CONF
load_module $MOD;
worker_processes 1;
pid $BASE/nginx.pid;
error_log $BASE/logs/error.log info;
events { worker_connections 64; }
http {
  access_log off;
  client_body_temp_path $BASE/client_body_temp;
  proxy_temp_path $BASE/proxy_temp;
  fastcgi_temp_path $BASE/fastcgi_temp;
  uwsgi_temp_path $BASE/uwsgi_temp;
  scgi_temp_path $BASE/scgi_temp;
  $MAX_HEADERS

  pagespeed FileCachePath $BASE/cache;

  # The origin: one script that needs Authorization, one that does not.
  server {
    listen 127.0.0.1:$PORT_ORIGIN;
    pagespeed off;
    default_type application/javascript;
    location = /auth.js {
      if (\$http_authorization = "") { return 401 "unauthorized\n"; }
      add_header Cache-Control "max-age=600";
      return 200 "var state = 'authorized';\n";
    }
    location = /plain.js { return 200 "var state = 'plain';\n"; }
  }

  server {
    listen 127.0.0.1:$PORT;
    server_name localhost;
    pagespeed on;
    pagespeed InPlaceResourceOptimization on;
    location / { proxy_pass http://127.0.0.1:$PORT_ORIGIN; }
  }
}
CONF

NGINX_RUN -t -c "$BASE/nginx.conf" -p "$BASE"
NGINX_RUN -c "$BASE/nginx.conf" -p "$BASE"
trap 'NGINX_RUN -c "$BASE/nginx.conf" -p "$BASE" -s stop 2>/dev/null || true' EXIT
sleep 1

FILLER=()
for i in $(seq 1 "$FILLER_LINES"); do FILLER+=(-H "X-Filler-$i: v"); done

URL="http://127.0.0.1:$PORT"
status() { curl -s --max-time 10 -o /dev/null -w '%{http_code}' "$@"; }
cache_control() {
  curl -s --max-time 10 -o /dev/null -D - "$@" |
    tr -d '\r' | sed -n 's/^[Cc]ache-[Cc]ontrol: *//p' | tr '\n' ' '
}

fail=0
check() {  # check <label> <expected> <actual>
  if [ "$3" = "$2" ]; then echo "PASS  $1 -> $3"; else echo "FAIL  $1 -> got $3, want $2"; fail=1; fi
}

check "request headers reach the module" "200" \
  "$(status "${FILLER[@]}" "$URL/plain.js?probe")"

# Several rounds, with time for a recording to finish in between.
for round in 1 2 3; do
  check "authorized, many header lines ($round)" "200" \
    "$(status "${FILLER[@]}" -H "Authorization: Bearer test" "$URL/auth.js")"
  sleep 1
done
for round in 1 2 3; do
  check "later request without Authorization ($round)" "401" \
    "$(status "$URL/auth.js")"
  sleep 1
done

# The shared-cache lifetime: on the plain request it is there (in-place
# optimization is active), with a cookie and many header lines it is not.
cc=$(cache_control "$URL/plain.js?cc=plain")
case "$cc" in
  *s-maxage*) echo "PASS  plain request gets s-maxage -> $cc" ;;
  *) echo "FAIL  plain request gets s-maxage -> got [$cc]"; fail=1 ;;
esac
for round in 1 2; do
  cc=$(cache_control "${FILLER[@]}" -H "Cookie: session=1" \
    "$URL/plain.js?cc=cookie")
  case "$cc" in
    *s-maxage*) echo "FAIL  cookie, many header lines ($round) -> got [$cc]"; fail=1 ;;
    *) echo "PASS  cookie, many header lines gets no s-maxage ($round) -> [$cc]" ;;
  esac
done

warnings=$(grep -c 'exceeded maximum header count\|Exceeded maximum header count' \
  "$BASE/logs/error.log" || true)
echo "dropped-header warnings logged: $warnings"

if [ "$fail" -ne 0 ]; then
  echo "header_count_cap_smoke: FAILED"
  exit 1
fi
echo "header_count_cap_smoke: OK"
