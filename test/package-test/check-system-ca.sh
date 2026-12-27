#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
#
# check-system-ca.sh <nginx|httpd>
#
# The installed module must fetch over HTTPS with the CA certificates of the
# system when neither SslCertFile nor SslCertDirectory is set. Distributions
# keep those certificates in different places.
#
# Runs as root in a throwaway Enterprise Linux container in which the server
# and the module's package are installed. A local HTTPS server gets a
# certificate of a new CA, the CA goes into the system's store, and a page of
# the server must get its image rewritten. Before that the CA is not in the
# store yet, and the image must stay as it is: certificates are verified.
set -euo pipefail

die() { echo "::error::check-system-ca: $*" >&2; exit 1; }
SERVER="${1:-}"
case "$SERVER" in
  nginx) DOC_ROOT=/usr/share/nginx/html LOG=/var/log/nginx/error.log ;;
  httpd) DOC_ROOT=/var/www/html LOG=/var/log/httpd/error_log ;;
  *) die "usage: $0 <nginx|httpd>" ;;
esac
IMAGE="$(cd "$(dirname "$0")/../.." && pwd)/install/mod_pagespeed_example/images/Puzzle.jpg"
[ -f "$IMAGE" ] || die "no test image at $IMAGE"
for tool in curl openssl python3; do
  command -v "$tool" >/dev/null || die "$tool is not installed"
done

WORK="$(mktemp -d)"
ORIGIN_PID=
cleanup() {
  [ -z "$ORIGIN_PID" ] || kill "$ORIGIN_PID" 2>/dev/null || true
  rm -rf "$WORK"
}
trap cleanup EXIT

mkdir "$WORK/www"
cp "$IMAGE" "$WORK/www/image.jpg"
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=System CA test" \
  -keyout "$WORK/ca.key" -out "$WORK/ca.pem" 2>/dev/null
openssl req -newkey rsa:2048 -nodes -subj "/CN=origin.test" \
  -keyout "$WORK/key.pem" -out "$WORK/csr.pem" 2>/dev/null
printf 'subjectAltName=DNS:origin.test\nextendedKeyUsage=serverAuth\n' >"$WORK/ext"
openssl x509 -req -in "$WORK/csr.pem" -CA "$WORK/ca.pem" -CAkey "$WORK/ca.key" \
  -CAcreateserial -days 2 -extfile "$WORK/ext" -out "$WORK/cert.pem" 2>/dev/null

cat >"$WORK/origin.py" <<'PY'
import functools
import http.server
import ssl
import sys


class Handler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Cache-Control", "max-age=3600")
        super().end_headers()


work = sys.argv[1]
server = http.server.ThreadingHTTPServer(
    ("127.0.0.1", 8443), functools.partial(Handler, directory=work + "/www"))
context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
context.load_cert_chain(work + "/cert.pem", work + "/key.pem")
server.socket = context.wrap_socket(server.socket, server_side=True)
server.serve_forever()
PY
echo "127.0.0.1 origin.test" >>/etc/hosts
python3 -I "$WORK/origin.py" "$WORK" >"$WORK/origin.log" 2>&1 &
ORIGIN_PID=$!
for ((i = 0; ; i++)); do
  if curl -s -o /dev/null --fail --max-time 5 --cacert "$WORK/ca.pem" \
    https://origin.test:8443/image.jpg; then
    break
  fi
  [ "$i" -lt 30 ] || die "the local HTTPS server does not answer: $(tail -5 "$WORK/origin.log")"
  sleep 1
done

mkdir -p "$DOC_ROOT"
echo '<html><body><img src="https://origin.test:8443/image.jpg"></body></html>' \
  >"$DOC_ROOT/system-ca.html"

if [ "$SERVER" = nginx ]; then
  mkdir -p "$WORK/cache"
  chmod 755 "$WORK"
  chown nginx "$WORK/cache"
  cat >/etc/nginx/conf.d/system-ca.conf <<EOT
error_log $LOG warn;
pagespeed on;
pagespeed FileCachePath $WORK/cache;
pagespeed RewriteLevel PassThrough;
pagespeed EnableFilters recompress_images;
pagespeed Domain https://origin.test:8443;
server { listen 8081; server_name system-ca.test; root $DOC_ROOT; }
EOT
  server_start() { nginx; }
  server_stop() { nginx -s stop; }
else
  # The package's own pagespeed.conf names the certificates; a site's own file
  # often does not.
  sed -i '/ModPagespeedSslCert/d' /etc/httpd/conf.d/pagespeed.conf
  cat >/etc/httpd/conf.d/zz-system-ca.conf <<EOT
ServerName localhost
Listen 8081
ModPagespeed on
ModPagespeedRewriteLevel PassThrough
ModPagespeedEnableFilters recompress_images
ModPagespeedDomain https://origin.test:8443
EOT
  server_start() { httpd -k start; }
  server_stop() { httpd -k stop; }
fi

# rewritten <seconds>: whether the image gets a rewritten address in time.
rewritten() {
  local i
  for ((i = 0; i < $1; i++)); do
    if curl -s --max-time 5 http://127.0.0.1:8081/system-ca.html |
      grep -E 'image\.jpg\.pagespeed\.' >/dev/null; then
      return 0
    fi
    sleep 1
  done
  return 1
}

: >"$LOG"
server_start
if rewritten 5; then
  die "$SERVER fetched from a server whose certificate the system does not trust"
fi
# libcurl's text for a certificate it cannot verify, or for a CA file it cannot
# read; a refused connection must not count.
grep -E 'Fetch failed \((SSL peer certificate|Problem with the SSL CA cert)' "$LOG" >/dev/null ||
  die "$SERVER did not refuse the certificate: $(tail -5 "$LOG")"
server_stop
sleep 2

cp "$WORK/ca.pem" /etc/pki/ca-trust/source/anchors/system-ca-test.pem
update-ca-trust extract
curl -s -o /dev/null --fail https://origin.test:8443/image.jpg ||
  die "the system's curl does not trust the test CA, so the test is broken"
if [ "$SERVER" = nginx ]; then
  rm -rf "$WORK/cache"
  mkdir "$WORK/cache"
  chown nginx "$WORK/cache"
else
  rm -rf /var/cache/mod_pagespeed/*
fi
: >"$LOG"
server_start
if ! rewritten 30; then
  grep -F "Fetch failed" "$LOG" | tail -3 >&2 || true
  die "$SERVER cannot fetch over HTTPS with nothing set, although the system trusts the certificate"
fi
server_stop
echo "==> PASSED: $SERVER fetches over HTTPS with the system's CA certificates"
