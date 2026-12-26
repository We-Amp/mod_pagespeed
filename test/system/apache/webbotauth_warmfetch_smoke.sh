#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

# Live check of fetched Web Bot Auth key directories on Apache: a running
# httpd (mpm_event, several child processes) that loads libmod_pagespeed.so.
#
#   1. TWO DIRECTORIES: WebBotAuthKeyDirectoryUrl lists two HTTPS directories
#      on two hosts, one with a kid and one without, and no key file. The
#      children's background warmers fetch them; a signed request whose key
#      is in either directory then verifies (X_VERIFIED_BOT, sent back here
#      through mod_headers), the kid-less key by its thumbprint, and a keyid
#      no directory has stays "unknown". The request path never fetches.
#   2. ONE FETCH PER CACHE PATH: the children share one cache path, so each
#      directory is fetched once per refresh, not once per child.
#   3. GRACEFUL RESTART: after "httpd -k graceful" the new children read the
#      cached keys and requests keep verifying.
#   4. OFF: with an allow_* token in FetchHttps nothing is fetched, the
#      startup line says why, and a signed request stays "unknown".
#   5. ONE LINE PER DIRECTORY: the same two directories written as two
#      WebBotAuthKeyDirectoryUrl lines verify the same, each fetched once.
#   6. UNKNOWN SIGNERS: with WebBotAuthAcceptUnknownSigners on, a keyid no
#      directory has reads "unverified" (scenario 1 shows "unknown" with it
#      off), and the directories' own keys still verify.
#
# Key-directory fetches only go to public addresses and always verify the
# certificate and host name, so the directories are HTTPS stubs on
# STUB_ADDR and STUB2_ADDR (default 1.2.3.4 and 1.2.3.5), put on the loopback
# interface of the test's own network namespace (a container, or a runner
# that sets WBA_SMOKE_ISOLATED_NETNS=1). Run as root with CAP_NET_ADMIN:
# docker run --cap-add=NET_ADMIN --user 0:0. Their certificate is issued by
# a test CA made here; httpd trusts it through SslCertFile.
#
# REPRODUCE (inside the pagespeed1.1-dev container, repo at /workspace):
#   bazel build --config=ci //:libmod_pagespeed.so \
#     //pagespeed/kernel/webbotauth:webbotauth_sign_tool
#   bash test/system/apache/webbotauth_warmfetch_smoke.sh
#
# Override with TOOL=, MOD=, HTTPD=, MODULES=, PORT=, STUBPORT=, STUB_ADDR=,
# STUB2_ADDR=, BASE=.
set -euo pipefail

WORKSPACE="${WORKSPACE:-/workspace}"
SERVER_GONE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/pagespeed_test_framework/server_gone.py"
TOOL="${TOOL:-$WORKSPACE/bazel-bin/pagespeed/kernel/webbotauth/webbotauth_sign_tool}"
MOD="${MOD:-$WORKSPACE/bazel-bin/libmod_pagespeed.so}"
HTTPD="${HTTPD:-/usr/sbin/apache2}"
MODULES="${MODULES:-/usr/lib/apache2/modules}"
PORT="${PORT:-8997}"
STUBPORT="${STUBPORT:-9443}"
BASE="${BASE:-/tmp/wba_apache_warmfetch_smoke}"
WARM_TIMEOUT_S="${WARM_TIMEOUT_S:-50}"  # first fetch comes (1 + pid%30)s in

STUB_ADDR="${STUB_ADDR:-1.2.3.4}"
STUB2_ADDR="${STUB2_ADDR:-1.2.3.5}"
DIR_PATH="/.well-known/http-message-signatures-directory"
STUB_ORIGIN="https://$STUB_ADDR:$STUBPORT"
STUB2_ORIGIN="https://$STUB2_ADDR:$STUBPORT"

for f in "$TOOL" "$MOD" "$HTTPD" "$MODULES/mod_mpm_event.so" \
         "$MODULES/mod_headers.so" "$MODULES/mod_authz_core.so"; do
  [ -e "$f" ] || { echo "MISSING: $f"; exit 2; }
done
for c in python3 openssl ip curl; do
  command -v "$c" >/dev/null || { echo "MISSING: $c"; exit 2; }
done
if [ "$(id -u)" != "0" ]; then
  echo "MISSING: run as root (httpd starts its children as another user)"
  exit 2
fi
RUN_USER="${RUN_USER:-www-data}"
id "$RUN_USER" >/dev/null 2>&1 || RUN_USER=daemon

# The stub addresses go on the loopback interface of the test's own network
# namespace only, never on a host's.
ADDED=()
for addr in "$STUB_ADDR" "$STUB2_ADDR"; do
  ip -o addr show | grep -q " $addr/" && continue
  if [ -f /.dockerenv ] || [ "${WBA_SMOKE_ISOLATED_NETNS:-}" = "1" ]; then
    ip addr add "$addr/32" dev lo || {
      echo "MISSING: cannot add $addr to lo (needs CAP_NET_ADMIN)"; exit 2; }
    ADDED+=("$addr")
  else
    echo "MISSING: $addr is not configured and this is not an isolated"
    echo "         network namespace; set WBA_SMOKE_ISOLATED_NETNS=1 in one"
    exit 2
  fi
done

rm -rf "$BASE"
mkdir -p "$BASE"/{www,run,logs}
echo "ok" > "$BASE/www/wba-probe"

# Key 0 is published by directory A under kid "a-key"; key 1 by directory B
# without a kid.
"$TOOL" --emit=jwks --kid=a-key > "$BASE/dir_a.json"
"$TOOL" --emit=jwks --key=1 --kid=unused > "$BASE/b_with_kid.json"
TP_B=$(python3 - "$BASE/b_with_kid.json" "$BASE/dir_b.json" <<'PY'
import base64, hashlib, json, sys
d = json.load(open(sys.argv[1]))
keys = d["keys"] if "keys" in d else [d]
for k in keys:
    k.pop("kid", None)
json.dump({"keys": keys}, open(sys.argv[2], "w"))
k = keys[0]
canon = '{"crv":"%s","kty":"%s","x":"%s"}' % (k["crv"], k["kty"], k["x"])
print(base64.urlsafe_b64encode(hashlib.sha256(canon.encode()).digest())
      .decode().rstrip("="))
PY
)
sign_as() {  # $1 = --key number, $2 = keyid, $3 = output prefix
  "$TOOL" --emit=headers --key="$1" --kid="$2" --method=GET \
    --authority=localhost --path=/wba-probe > "$BASE/$3.txt"
}
sign_as 0 a-key a_key        # directory A's key under its kid
sign_as 1 "$TP_B" b_thumb    # directory B's kid-less key, by thumbprint
sign_as 1 b-key b_kid        # a keyid no directory has

# A test CA and one stub certificate for both addresses.
openssl req -x509 -newkey rsa:2048 -nodes -days 2 -subj "/CN=wba-test-ca" \
  -keyout "$BASE/ca.key" -out "$BASE/ca.crt" >/dev/null 2>&1
openssl req -newkey rsa:2048 -nodes -subj "/CN=$STUB_ADDR" \
  -keyout "$BASE/stub.key" -out "$BASE/stub.csr" >/dev/null 2>&1
printf 'subjectAltName=IP:%s,IP:%s\n' "$STUB_ADDR" "$STUB2_ADDR" \
  > "$BASE/stub.ext"
openssl x509 -req -in "$BASE/stub.csr" -CA "$BASE/ca.crt" -CAkey "$BASE/ca.key" \
  -CAcreateserial -days 2 -extfile "$BASE/stub.ext" -out "$BASE/stub.crt" \
  >/dev/null 2>&1
chmod 644 "$BASE/ca.crt"

cat > "$BASE/stub.py" <<'PY'
import http.server, ssl, sys
jwks, cert, key, addr, port, log, path = (sys.argv[1], sys.argv[2],
    sys.argv[3], sys.argv[4], int(sys.argv[5]), sys.argv[6], sys.argv[7])
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with open(log, "a") as f:
            f.write(self.path + "\n")
        if self.path == path:
            with open(jwks, "rb") as f:
                body = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        else:
            self.send_response(404); self.end_headers()
    def log_message(self, *a):
        pass
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(cert, key)
httpd = http.server.HTTPServer((addr, port), H)
httpd.socket = ctx.wrap_socket(httpd.socket, server_side=True)
httpd.serve_forever()
PY

STUB_PIDS=()
HTTPD_RUNNING=""
cleanup() {
  [ -n "$HTTPD_RUNNING" ] && "$HTTPD" -f "$BASE/httpd.conf" -k stop 2>/dev/null || true
  for pid in "${STUB_PIDS[@]}"; do kill "$pid" 2>/dev/null || true; done
  for addr in "${ADDED[@]}"; do ip addr del "$addr/32" dev lo 2>/dev/null || true; done
}
trap cleanup EXIT

start_stub() {  # $1 = address, $2 = JWKS file, $3 = request log
  python3 "$BASE/stub.py" "$2" "$BASE/stub.crt" "$BASE/stub.key" "$1" \
    "$STUBPORT" "$3" "$DIR_PATH" &
  STUB_PIDS+=($!)
  for _ in $(seq 1 20); do
    if curl -fsS --cacert "$BASE/ca.crt" "https://$1:$STUBPORT$DIR_PATH" \
         >/dev/null 2>&1; then
      : > "$3"
      return 0
    fi
    sleep 0.25
  done
  echo "stub on $1 did not come up"; return 1
}

# The directory list as one comma-separated line, or with LIST_FORM=lines as
# one directive per directory.
LIST_FORM=comma
render_conf() {  # $1 = FetchHttps value, $2 = an extra directive (optional)
  local urls="ModPagespeedWebBotAuthKeyDirectoryUrl \"$STUB_ORIGIN$DIR_PATH, $STUB2_ORIGIN$DIR_PATH\""
  if [ "$LIST_FORM" = lines ]; then
    urls="ModPagespeedWebBotAuthKeyDirectoryUrl \"$STUB_ORIGIN$DIR_PATH\"
ModPagespeedWebBotAuthKeyDirectoryUrl \"$STUB2_ORIGIN$DIR_PATH\""
  fi
  rm -rf "$BASE/cache"
  mkdir -p "$BASE/cache"
  chown -R "$RUN_USER" "$BASE/cache"
  cat > "$BASE/httpd.conf" <<CONF
ServerRoot "$BASE"
DefaultRuntimeDir "$BASE/run"
PidFile "$BASE/run/httpd.pid"
Mutex file:$BASE/run default
ErrorLog "$BASE/logs/error.log"
LogLevel warn
Listen 127.0.0.1:$PORT
ServerName localhost
User $RUN_USER
Group $(id -gn "$RUN_USER")

LoadModule mpm_event_module $MODULES/mod_mpm_event.so
LoadModule authz_core_module $MODULES/mod_authz_core.so
LoadModule headers_module $MODULES/mod_headers.so
LoadModule pagespeed_module $MOD

# Two children, each with a few threads, that stay up.
StartServers 2
ServerLimit 2
ThreadsPerChild 4
MaxRequestWorkers 8
MinSpareThreads 1
MaxSpareThreads 8

DocumentRoot "$BASE/www"
<Directory "$BASE/www">
  Require all granted
</Directory>

ModPagespeed on
ModPagespeedFileCachePath "$BASE/cache"
ModPagespeedRewriteLevel PassThrough
ModPagespeedFetchHttps "$1"
ModPagespeedSslCertFile "$BASE/ca.crt"
ModPagespeedWebBotAuth on
ModPagespeedWebBotAuthTelemetry on
$urls
ModPagespeedWebBotAuthKeyDirectoryAllowlist "$STUB_ORIGIN,$STUB2_ORIGIN"
ModPagespeedWebBotAuthVerifiedBots "a-key@$STUB_ADDR=BotA,$TP_B=BotB"
ModPagespeedWebBotAuthKeyDirectoryRefreshSec 600
${2:-}

Header always set X-Verified-Bot "%{X_VERIFIED_BOT}e" env=X_VERIFIED_BOT
CONF
}

start_httpd() {
  "$HTTPD" -t -f "$BASE/httpd.conf"
  "$HTTPD" -f "$BASE/httpd.conf" -k start
  HTTPD_RUNNING=1
  sleep 2
}
stop_httpd() {
  python3 "$SERVER_GONE" "$BASE/run/httpd.pid" -- "$HTTPD" -f "$BASE/httpd.conf" -k stop
  HTTPD_RUNNING=""
}

verdict_of() {  # $1 = prefix of a sign_as output -> the X-Verified-Bot value
  local si s
  si=$(sed -n 's/^SIGINPUT=//p' "$BASE/$1.txt")
  s=$(sed -n 's/^SIG=//p' "$BASE/$1.txt")
  curl -fsS -D - -o /dev/null -H "Host: localhost" \
    -H "Signature-Input: $si" -H "Signature: $s" \
    "http://127.0.0.1:$PORT/wba-probe" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}

fail=0
expect_verdict() {  # $1 = label, $2 = sign_as prefix, $3 = wanted
  local got
  got="$(verdict_of "$2" || true)"
  if [ "$got" = "$3" ]; then
    echo "PASS  $1 -> '$got'"
  else
    echo "FAIL  $1 -> '$got' (want '$3')"
    fail=1
  fi
}
expect_fetches() {  # $1 = label, $2 = wanted per directory
  local a b
  a=$(grep -c "$DIR_PATH" "$BASE/stub_a.log" || true)
  b=$(grep -c "$DIR_PATH" "$BASE/stub_b.log" || true)
  if [ "$a" = "$2" ] && [ "$b" = "$2" ]; then
    echo "PASS  $1: each directory fetched $2 time(s)"
  else
    echo "FAIL  $1: directory A fetched $a, B $b time(s) (want $2 each)"
    echo "----- error.log tail -----"; tail -n 30 "$BASE/logs/error.log" || true
    fail=1
  fi
}
# Two answers may come from two child processes; each child reads the cached
# keys again within KeyDirectoryIndex::kRereadSec (5 s), so once one child has
# them, wait that long for every child to have them too.
wait_warm() {
  for _ in $(seq 1 "$WARM_TIMEOUT_S"); do
    if [ "$(verdict_of a_key || true)" = "BotA, ed25519-verified" ] &&
       [ "$(verdict_of b_thumb || true)" = "BotB, ed25519-verified" ]; then
      sleep 6
      return 0
    fi
    sleep 1
  done
  return 1
}

start_stub "$STUB_ADDR" "$BASE/dir_a.json" "$BASE/stub_a.log"
start_stub "$STUB2_ADDR" "$BASE/dir_b.json" "$BASE/stub_b.log"

echo "=== Scenario 1: TWO DIRECTORIES ==="
render_conf enable
start_httpd
children=$(pgrep -P "$(cat "$BASE/run/httpd.pid")" | wc -l | tr -d ' ')
echo "INFO  $children child processes"
wait_warm || true
expect_verdict "directory A's key, entry names its host" a_key "BotA, ed25519-verified"
expect_verdict "directory B's kid-less key, by thumbprint" b_thumb "BotB, ed25519-verified"
expect_verdict "a keyid no directory has" b_kid "unknown"

echo "=== Scenario 2: ONE FETCH PER CACHE PATH ($children children) ==="
# Every child's first attempt comes (1 + pid%30)s after it starts.
sleep "${SHARED_WAIT_S:-35}"
expect_fetches "one cache path" 1
if [ "$children" -lt 2 ]; then
  echo "FAIL  want at least 2 child processes, got $children"
  fail=1
fi

echo "=== Scenario 3: GRACEFUL RESTART ==="
"$HTTPD" -f "$BASE/httpd.conf" -k graceful
sleep 3
expect_verdict "after a graceful restart, directory A" a_key "BotA, ed25519-verified"
expect_verdict "after a graceful restart, directory B" b_thumb "BotB, ed25519-verified"
stop_httpd

echo "=== Scenario 4: OFF (FetchHttps carries an allow_* token) ==="
: > "$BASE/stub_a.log"
: > "$BASE/stub_b.log"
: > "$BASE/logs/error.log"
render_conf "enable,allow_self_signed"
start_httpd
sleep "${OFF_WAIT_S:-35}"
expect_verdict "no key fetch, signed request stays unknown" a_key "unknown"
expect_fetches "fetches off" 0
if grep -q 'FetchHttps has "allow_self_signed"' "$BASE/logs/error.log"; then
  echo "PASS  the startup line names the option"
else
  echo "FAIL  no startup line naming the option"
  fail=1
fi
stop_httpd

echo "=== Scenario 5: ONE LINE PER DIRECTORY ==="
: > "$BASE/stub_a.log"
: > "$BASE/stub_b.log"
LIST_FORM=lines
render_conf enable
start_httpd
wait_warm || true
expect_verdict "directory A's key" a_key "BotA, ed25519-verified"
expect_verdict "directory B's kid-less key, by thumbprint" b_thumb "BotB, ed25519-verified"
sleep "${SHARED_WAIT_S:-35}"
expect_fetches "one line per directory" 1
stop_httpd
LIST_FORM=comma

echo "=== Scenario 6: UNKNOWN SIGNERS ACCEPTED ==="
render_conf enable "ModPagespeedWebBotAuthAcceptUnknownSigners on"
start_httpd
wait_warm || true
expect_verdict "directory A's key, unchanged" a_key "BotA, ed25519-verified"
expect_verdict "a keyid no directory has" b_kid "unverified"
stop_httpd

[ "$fail" -eq 0 ] && echo "WEBBOTAUTH APACHE WARM-FETCH SMOKE: PASS"
exit "$fail"
