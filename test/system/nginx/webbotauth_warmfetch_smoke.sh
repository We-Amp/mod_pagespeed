#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# AgentPass A2 live smoke for the nginx Web-Bot-Auth NETWORK
# key-directory warm-fetch.
#
# Proves, against a RUNNING nginx loading ngx_pagespeed_module.so, that:
#   1. WARM PATH: with NO local WebBotAuthKeyDirectoryFile, the verifier resolves
#      a signer key purely from the background warm-fetch of a remote HTTPS JWKS
#      directory -> a valid Ed25519-signed request flips from "unknown" to
#      "<bot>, ed25519-verified" once the per-worker warmer thread has fetched.
#      (The request path itself reads CACHE-ONLY and never fetches; the flip is
#      driven entirely by the off-event-loop warmer populating the Cyclone cache.)
#   2. FAIL CLOSED: when the directory URL is NOT on the allowlist, the
#      warmer short-circuits, the cache stays empty, and the same valid-signature
#      request stays "unknown" (fail-closed; never a fetch on the request path).
#   3. TWO KEY SOURCES: with a local WebBotAuthKeyDirectoryFile AND the fetched
#      directory, each holding a key under one shared kid:
#        - a keyid that names a key in the local file is verified with the
#          file's key;
#        - a WebBotAuthVerifiedBots name is applied only when its entry is the
#          key's JWK thumbprint or names the key's source (keyid@file,
#          keyid@<WebBotAuthDirectoryHost>); a kid-only entry leaves the
#          request "signed-agent" and is reported once at configuration load;
#        - an entry that names the other source is not applied;
#        - each entry read as keyid@source is logged (notice) at
#          configuration load.
#   4. OFF: a server whose FetchHttps carries an allow_* token gets no
#      key-directory fetch at all (the stub sees no request), the verdict stays
#      "unknown", one line says so at startup, and the statistic
#      web_bot_auth_key_directory_fetch_disabled is 1 (0 in scenario 1); a
#      reload without the token sets it back to 0.
#   5. ONE FETCH PER CACHE PATH: with several workers on one FileCachePath and
#      shared-memory locks on, one worker fetches the directory per refresh;
#      the others read the keys it cached (the stub sees one fetch, not one
#      per worker).
#   6. TWO DIRECTORIES: WebBotAuthKeyDirectoryUrl lists two directories on two
#      hosts (no WebBotAuthDirectoryHost), one with a kid and one without:
#      each is fetched once by its own warmer, keys from both verify, each
#      directory is named by its host in WebBotAuthVerifiedBots, and the
#      kid-less key is matched by its thumbprint. The same list written as
#      two directives works the same.
#
# Key-directory fetches only go to public addresses and always verify the
# certificate and host name. The remote directory is therefore an HTTPS stub
# on STUB_ADDR (default 1.2.3.4), which this script puts on the loopback
# interface of its own network namespace only (a container, or a runner that
# sets WBA_SMOKE_ISOLATED_NETNS=1; needs CAP_NET_ADMIN: run the container with
# --cap-add=NET_ADMIN as root). Without one, the scenarios that need the stub
# are skipped. Its certificate is
# issued by a test CA made here, with an IP SAN for STUB_ADDR, and nginx
# trusts that CA through SslCertFile; FetchHttps is plain "enable".
# Signatures + JWKS come from //pagespeed/kernel/webbotauth:webbotauth_sign_tool
# (same serializer the verifier checks; deterministic keypair).
#
# REPRODUCE (inside the pagespeed1.1-dev container, repo mounted at /workspace,
# started with --cap-add=NET_ADMIN):
#   bazel build --config=ci \
#     //pagespeed/nginx:ngx_pagespeed_module.so \
#     //pagespeed/kernel/webbotauth:webbotauth_sign_tool
#   bash test/system/nginx/webbotauth_warmfetch_smoke.sh
#
# Override artifact locations / ports with TOOL=, MOD=, NGINX=, PORT=, STUBPORT=,
# and the stub address with STUB_ADDR=.
set -euo pipefail

WORKSPACE="${WORKSPACE:-/workspace}"
SERVER_GONE="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/pagespeed_test_framework/server_gone.py"
TOOL="${TOOL:-$WORKSPACE/bazel-bin/pagespeed/kernel/webbotauth/webbotauth_sign_tool}"
MOD="${MOD:-$WORKSPACE/bazel-bin/pagespeed/nginx/ngx_pagespeed_module.so}"
NGINX="${NGINX:-/usr/local/src/nginx/objs/nginx}"
PORT="${PORT:-8998}"
STUBPORT="${STUBPORT:-9443}"
KID="${KID:-test-key-1}"
BOT="${BOT:-testbot}"
BASE="${BASE:-/tmp/wba_warmfetch_smoke}"
WARM_TIMEOUT_S="${WARM_TIMEOUT_S:-45}"  # warmer initial delay is (1+pid%30)s

STUB_ADDR="${STUB_ADDR:-1.2.3.4}"
DIR_HOST="$STUB_ADDR"
STUB_ORIGIN="https://$STUB_ADDR:$STUBPORT"
STUB_URL="$STUB_ORIGIN/jwks.json"
# The second directory of scenario 6, on a second address.
STUB2_ADDR="${STUB2_ADDR:-1.2.3.5}"
STUB2_ORIGIN="https://$STUB2_ADDR:$STUBPORT"
STUB2_URL="$STUB2_ORIGIN/.well-known/http-message-signatures-directory"

for f in "$TOOL" "$MOD" "$NGINX"; do
  [ -x "$f" ] || [ -f "$f" ] || { echo "MISSING: $f (build it first)"; exit 2; }
done
command -v python3 >/dev/null || { echo "MISSING: python3"; exit 2; }
command -v openssl >/dev/null || { echo "MISSING: openssl"; exit 2; }
command -v ip >/dev/null || { echo "MISSING: ip"; exit 2; }

# Put STUB_ADDR on the loopback interface for the stub to listen on, but
# only inside a network namespace of the test's own: never on a host's
# loopback. A Docker container (/.dockerenv) counts as one, as does a runner
# that says so with WBA_SMOKE_ISOLATED_NETNS=1. Elsewhere the scenarios that
# need the stub are skipped, unless STUB_ADDR is already configured.
STUB_OK=""
ADDED_ADDR=""
ADDED_ADDR2=""
if ip -o addr show | grep -q " $STUB_ADDR/"; then
  STUB_OK=1
elif [ -f /.dockerenv ] || [ "${WBA_SMOKE_ISOLATED_NETNS:-}" = "1" ]; then
  if ip addr add "$STUB_ADDR/32" dev lo 2>/dev/null; then
    STUB_OK=1
    ADDED_ADDR=1
    if ! ip -o addr show | grep -q " $STUB2_ADDR/"; then
      ip addr add "$STUB2_ADDR/32" dev lo && ADDED_ADDR2=1
    fi
  else
    echo "MISSING: cannot add $STUB_ADDR to lo in this namespace (needs"
    echo "         CAP_NET_ADMIN: docker run --cap-add=NET_ADMIN as root)"
    exit 2
  fi
fi

rm -rf "$BASE"
mkdir -p "$BASE"/www
echo "ok" > "$BASE/www/wba-probe"

# Signer public key (JWKS the stub serves) + a fresh valid signed header set.
"$TOOL" --emit=jwks --kid="$KID" > "$BASE/jwks.json"
"$TOOL" --emit=headers --kid="$KID" --method=GET --authority=localhost --path=/wba-probe > "$BASE/valid.txt"
V_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/valid.txt")
V_SIG=$(sed -n 's/^SIG=//p' "$BASE/valid.txt")
# What the stub serves; scenario 3 swaps it for a two-key directory.
cp "$BASE/jwks.json" "$BASE/dir.json"

# Scenario 3 material: a SECOND keypair (--key=1). The directory publishes it
# under the same kid as the file's key and under its own kid "dir-key".
DIR_KID="dir-key"
DIR_BOT="dirbot"
TP_BOT="thumbbot"
"$TOOL" --emit=jwks --key=1 --kid="$KID" > "$BASE/dir_same_kid.json"
"$TOOL" --emit=jwks --key=1 --kid="$DIR_KID" > "$BASE/dir_own_kid.json"
# The two-key directory document, and the second key's RFC 7638 thumbprint.
TP2=$(python3 - "$BASE/dir_same_kid.json" "$BASE/dir_own_kid.json" "$BASE/dir_two.json" <<'PY'
import base64, hashlib, json, sys
a = json.load(open(sys.argv[1])); b = json.load(open(sys.argv[2]))
keys = lambda d: d["keys"] if "keys" in d else [d]
json.dump({"keys": keys(a) + keys(b)}, open(sys.argv[3], "w"))
x = keys(b)[0]["x"]
canon = '{"crv":"Ed25519","kty":"OKP","x":"%s"}' % x
print(base64.urlsafe_b64encode(hashlib.sha256(canon.encode()).digest()).decode().rstrip("="))
PY
)
sign_as() {  # $1 = --key number, $2 = keyid, $3 = output prefix
  "$TOOL" --emit=headers --key="$1" --kid="$2" --method=GET --authority=localhost --path=/wba-probe > "$BASE/$3.txt"
}
sign_as 1 "$KID" same_kid      # the directory's key under the file's kid
sign_as 1 "$DIR_KID" own_kid   # the directory's key under its own kid
sign_as 1 "$TP2" thumbprint    # the directory's key, keyid = its thumbprint
sign_as 0 "a-key" a_key        # the first key under scenario 6's kid

# Scenario 6 directories: the first key under kid "a-key", and the second key
# without a kid.
"$TOOL" --emit=jwks --kid="a-key" > "$BASE/dir_a.json"
python3 - "$BASE/dir_own_kid.json" "$BASE/dir_b.json" <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
keys = d["keys"] if "keys" in d else [d]
for k in keys:
    k.pop("kid", None)
json.dump({"keys": keys}, open(sys.argv[2], "w"))
PY

# A test CA, and the stub's certificate from it with an IP SAN for STUB_ADDR;
# nginx trusts the CA through SslCertFile.
openssl req -x509 -newkey rsa:2048 -nodes -days 1 \
  -keyout "$BASE/ca.key" -out "$BASE/ca.crt" \
  -subj "/CN=wba smoke test CA" >/dev/null 2>&1
openssl req -newkey rsa:2048 -nodes -keyout "$BASE/stub.key" \
  -out "$BASE/stub.csr" -subj "/CN=$STUB_ADDR" >/dev/null 2>&1
printf 'subjectAltName=IP:%s,IP:%s\n' "$STUB_ADDR" "$STUB2_ADDR" > "$BASE/stub.ext"
openssl x509 -req -in "$BASE/stub.csr" -CA "$BASE/ca.crt" -CAkey "$BASE/ca.key" \
  -CAcreateserial -days 1 -extfile "$BASE/stub.ext" \
  -out "$BASE/stub.crt" >/dev/null 2>&1

# Minimal HTTPS JWKS stub.
cat > "$BASE/stub.py" <<'PY'
import http.server, ssl, sys
jwks, cert, key, addr, port, log = (sys.argv[1], sys.argv[2], sys.argv[3],
                                    sys.argv[4], int(sys.argv[5]), sys.argv[6])
class H(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with open(log, "a") as f:
            f.write(self.path + "\n")
        if self.path in ("/jwks.json",
                         "/.well-known/http-message-signatures-directory"):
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

STUB_PID=""
STUB2_PID=""
NGINX_RUNNING=""
cleanup() {
  [ -n "$NGINX_RUNNING" ] && "$NGINX" -c "$BASE/nginx.conf" -p "$BASE" -s stop 2>/dev/null || true
  [ -n "$STUB_PID" ] && kill "$STUB_PID" 2>/dev/null || true
  [ -n "$STUB2_PID" ] && kill "$STUB2_PID" 2>/dev/null || true
  [ -n "$ADDED_ADDR" ] && ip addr del "$STUB_ADDR/32" dev lo 2>/dev/null || true
  [ -n "$ADDED_ADDR2" ] && ip addr del "$STUB2_ADDR/32" dev lo 2>/dev/null || true
}
trap cleanup EXIT

start_stub() {
  python3 "$BASE/stub.py" "$BASE/dir.json" "$BASE/stub.crt" "$BASE/stub.key" \
    "$STUB_ADDR" "$STUBPORT" "$BASE/stub_requests.log" &
  STUB_PID=$!
  # Wait until the stub answers over TLS.
  for _ in $(seq 1 20); do
    if curl -fsS --cacert "$BASE/ca.crt" "$STUB_URL" >/dev/null 2>&1; then return 0; fi
    sleep 0.25
  done
  echo "stub did not come up"; return 1
}

# The second directory's stub, on STUB2_ADDR, serving dir_b.json.
start_stub2() {
  python3 "$BASE/stub.py" "$BASE/dir_b.json" "$BASE/stub.crt" "$BASE/stub.key" \
    "$STUB2_ADDR" "$STUBPORT" "$BASE/stub2_requests.log" &
  STUB2_PID=$!
  for _ in $(seq 1 20); do
    if curl -fsS --cacert "$BASE/ca.crt" "$STUB2_URL" >/dev/null 2>&1; then return 0; fi
    sleep 0.25
  done
  echo "second stub did not come up"; return 1
}

# Render an nginx config. $1 = allowlist origin (use a wrong origin to force
# the fail-closed/off-allowlist path). $2 = optional local key file; without
# it warm-fetch is the ONLY key source. $3 = optional WebBotAuthVerifiedBots
# value (default "$KID=$BOT"). $4 = optional FetchHttps value (default
# "enable"). CONF_WORKERS (default 1) is worker_processes; CONF_EXTRA is
# added to the http block. CONF_DIRECTORIES, when set, replaces the
# WebBotAuthDirectoryHost and WebBotAuthKeyDirectoryUrl lines.
CONF_WORKERS=1
CONF_EXTRA=""
CONF_DIRECTORIES=""
render_conf() {
  local allowlist="$1"
  local keyfile="${2:-}"
  local bots="${3:-$KID=$BOT}"
  local fetch_https="${4:-enable}"
  local keyfile_directive=""
  local directories="${CONF_DIRECTORIES:-pagespeed WebBotAuthDirectoryHost $DIR_HOST;
  pagespeed WebBotAuthKeyDirectoryUrl $STUB_URL;}"
  if [ -n "$keyfile" ]; then
    keyfile_directive="pagespeed WebBotAuthKeyDirectoryFile $keyfile;"
  fi
  rm -rf "$BASE"/{cache,logs,client_body_temp,proxy_temp,fastcgi_temp,uwsgi_temp,scgi_temp}
  mkdir -p "$BASE"/{cache,logs,client_body_temp,proxy_temp,fastcgi_temp,uwsgi_temp,scgi_temp}
  cat > "$BASE/nginx.conf" <<CONF
load_module $MOD;
worker_processes $CONF_WORKERS;
pid $BASE/nginx.pid;
error_log $BASE/logs/error.log info;
events { worker_connections 64; }
http {
  access_log $BASE/logs/access.log;
  client_body_temp_path $BASE/client_body_temp;
  proxy_temp_path $BASE/proxy_temp;
  fastcgi_temp_path $BASE/fastcgi_temp;
  uwsgi_temp_path $BASE/uwsgi_temp;
  scgi_temp_path $BASE/scgi_temp;
  default_type text/plain;
  sendfile off;

  pagespeed on;
  pagespeed FileCachePath $BASE/cache;
  pagespeed FetchHttps "$fetch_https";
  pagespeed SslCertFile $BASE/ca.crt;
  pagespeed StatisticsPath /ngx_pagespeed_statistics;

  pagespeed WebBotAuth on;
  pagespeed WebBotAuthTelemetry on;
  pagespeed WebBotAuthVerifiedBots "$bots";
  $keyfile_directive
  # A2 warm-fetch: remote HTTPS JWKS. Refresh floor is 60s; the initial fetch
  # fires (1 + pid%30)s after worker start.
  $directories
  pagespeed WebBotAuthKeyDirectoryAllowlist $allowlist;
  pagespeed WebBotAuthKeyDirectoryRefreshSec 60;
  $CONF_EXTRA

  server {
    listen 127.0.0.1:$PORT;
    server_name localhost;
    root $BASE/www;
    add_header X-Verified-Bot \$x_verified_bot always;
    location / { try_files \$uri =404; }
    # Statistics page (its own location: the catch-all's try_files would 404
    # it before the pagespeed content handler could route it).
    location /ngx_pagespeed_statistics { }
  }
}
CONF
}

start_nginx() {
  "$NGINX" -t -c "$BASE/nginx.conf" -p "$BASE"
  "$NGINX" -c "$BASE/nginx.conf" -p "$BASE"
  NGINX_RUNNING=1
  sleep 1
}
stop_nginx() {
  python3 "$SERVER_GONE" "$BASE/nginx.pid" -- "$NGINX" -c "$BASE/nginx.conf" -p "$BASE" -s stop
  NGINX_RUNNING=""
}

# Read one counter off the pagespeed statistics page.
stat() {
  curl -fsS "http://127.0.0.1:$PORT/ngx_pagespeed_statistics" \
    | tr ',' '\n' | sed -n "s/.*\"$1\": *\([0-9][0-9]*\).*/\1/p" | head -1
}

expect_stat() {  # $1 = label, $2 = statistic, $3 = wanted value
  local got
  got="$(stat "$2" || true)"
  if [ "$got" = "$3" ]; then
    echo "PASS  $1: $2 = $got"
  else
    echo "FAIL  $1: $2 = '$got' (want $3)"
    fail=1
  fi
}

verdict() {  # valid-signature probe -> the X-Verified-Bot header value
  curl -fsS -D - -o /dev/null \
    -H "Host: localhost" -H "User-Agent: TestBot/1.0" \
    -H "Signature-Input: $V_SIGINPUT" -H "Signature: $V_SIG" \
    "http://127.0.0.1:$PORT/wba-probe" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}

verdict_of() {  # $1 = prefix of a sign_as output -> the X-Verified-Bot value
  local si s
  si=$(sed -n 's/^SIGINPUT=//p' "$BASE/$1.txt")
  s=$(sed -n 's/^SIG=//p' "$BASE/$1.txt")
  curl -fsS -D - -o /dev/null \
    -H "Host: localhost" -H "User-Agent: TestBot/1.0" \
    -H "Signature-Input: $si" -H "Signature: $s" \
    "http://127.0.0.1:$PORT/wba-probe" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}

# Wait until the fetched directory is warm: the directory's own kid stops
# classifying as "unknown". Returns non-zero if it never does.
wait_dir_warm() {
  local got=""
  for _ in $(seq 1 "$WARM_TIMEOUT_S"); do
    got="$(verdict_of own_kid || true)"
    [ -n "$got" ] && [ "$got" != "unknown" ] && return 0
    sleep 1
  done
  echo "FAIL  the fetched directory never warmed (last='$got')"
  echo "----- error.log tail -----"; tail -n 30 "$BASE/logs/error.log" 2>/dev/null || true
  return 1
}

expect_verdict() {  # $1 = label, $2 = sign_as prefix ("valid" = the file's key), $3 = wanted
  local got
  if [ "$2" = "valid" ]; then got="$(verdict || true)"; else got="$(verdict_of "$2" || true)"; fi
  if [ "$got" = "$3" ]; then
    echo "PASS  $1 -> '$got'"
  else
    echo "FAIL  $1 -> '$got' (want '$3')"
    fail=1
  fi
}

expect_source_warnings() {  # $1 = label, $2 = wanted number of load warnings
  local n
  # One warning per entry per configuration load; nginx -t and the start
  # each load once, so compare distinct entries.
  n=$({ grep "names no key source" "$BASE/logs/error.log" 2>/dev/null || true; } \
        | sed -n 's/.*WebBotAuthVerifiedBots entry "\([^"]*\)".*/\1/p' | sort -u | wc -l | tr -d ' ')
  if [ "$n" = "$2" ]; then
    echo "PASS  $1: $n verified-bot entries reported at load"
  else
    echo "FAIL  $1: $n verified-bot entries reported at load (want $2)"
    fail=1
  fi
}

fail=0

echo "=== Scenario 1: WARM PATH (stub up, allowlist correct) ==="
if [ -n "$STUB_OK" ]; then
  start_stub
  render_conf "$STUB_ORIGIN"
  start_nginx
  got=""
  for _ in $(seq 1 "$WARM_TIMEOUT_S"); do
    got="$(verdict || true)"
    [ "$got" = "$BOT, ed25519-verified" ] && break
    sleep 1
  done
  if [ "$got" = "$BOT, ed25519-verified" ]; then
    echo "PASS  warm-fetch resolved -> '$got'"
  else
    echo "FAIL  warm-fetch never resolved (last='$got', want '$BOT, ed25519-verified')"
    echo "----- error.log tail -----"; tail -n 30 "$BASE/logs/error.log" 2>/dev/null || true
    fail=1
  fi
  expect_stat "fetches on" web_bot_auth_key_directory_fetch_disabled 0
  stop_nginx
else
  echo "SKIP  scenario 1 skipped: needs an isolated network namespace"
fi

echo "=== Scenario 2: FAIL CLOSED (directory URL off the allowlist) ==="
# allowlist points at a DIFFERENT origin -> warmer short-circuits, cache empty.
render_conf "https://example.invalid"
start_nginx
bad=0
for _ in $(seq 1 8); do
  got="$(verdict || true)"
  if [ "$got" = "$BOT, ed25519-verified" ]; then bad=1; break; fi
  sleep 1
done
if [ "$bad" -eq 0 ]; then
  echo "PASS  off-allowlist stayed fail-closed -> '$got'"
else
  echo "FAIL  off-allowlist resolved a key (should never warm-fetch)"
  fail=1
fi
stop_nginx

expect_log_entries() {  # $1 = label, $2 = message text, $3 = wanted number of distinct entries
  local n
  n=$({ grep -F "$2" "$BASE/logs/error.log" 2>/dev/null || true; } \
        | sed -n 's/.*WebBotAuthVerifiedBots entry "\([^"]*\)".*/\1/p' | sort -u | wc -l | tr -d ' ')
  if [ "$n" = "$3" ]; then
    echo "PASS  $1: $n entries logged with '$2'"
  else
    echo "FAIL  $1: $n entries logged with '$2' (want $3)"
    fail=1
  fi
}

echo "=== Scenario 3: TWO KEY SOURCES (local file + fetched directory) ==="
if [ -n "$STUB_OK" ]; then
  # The directory now publishes the second key under the file's kid and under
  # its own kid; the local file holds the first key under that same kid.
  cp "$BASE/dir_two.json" "$BASE/dir.json"

  echo "--- 3a: kid-only entries, and one thumbprint entry ---"
  render_conf "$STUB_ORIGIN" "$BASE/jwks.json" "$KID=$BOT,$DIR_KID=$DIR_BOT,$TP2=$TP_BOT"
  start_nginx
  if wait_dir_warm; then
    expect_verdict "file key, kid-only entry stays signed-agent" valid "signed-agent"
    expect_verdict "directory key under its own kid, kid-only entry stays signed-agent" own_kid "signed-agent"
    expect_verdict "a kid the file names is checked against the file's key" same_kid "unknown"
    expect_verdict "thumbprint entry is applied" thumbprint "$TP_BOT, ed25519-verified"
    expect_source_warnings "3a" 2
  else
    fail=1
  fi
  stop_nginx

  echo "--- 3b: entries that name their key source ---"
  render_conf "$STUB_ORIGIN" "$BASE/jwks.json" "$KID@file=$BOT,$DIR_KID@$DIR_HOST=$DIR_BOT"
  start_nginx
  if wait_dir_warm; then
    expect_verdict "file key, entry names the file" valid "$BOT, ed25519-verified"
    expect_verdict "directory key, entry names the directory host" own_kid "$DIR_BOT, ed25519-verified"
    expect_verdict "a kid the file names is checked against the file's key" same_kid "unknown"
    expect_source_warnings "3b" 0
    expect_log_entries "3b" "is read as a key id and the key source" 2
  else
    fail=1
  fi
  stop_nginx

  echo "--- 3c: entries that name the other source ---"
  render_conf "$STUB_ORIGIN" "$BASE/jwks.json" "$KID@$DIR_HOST=$BOT,$DIR_KID@file=$DIR_BOT"
  start_nginx
  if wait_dir_warm; then
    expect_verdict "file key, entry names the directory" valid "signed-agent"
    expect_verdict "directory key, entry names the file" own_kid "signed-agent"
    expect_verdict "a kid the file names is checked against the file's key" same_kid "unknown"
  else
    fail=1
  fi
  stop_nginx
else
  echo "SKIP  scenario 3 skipped: needs an isolated network namespace"
fi

echo "=== Scenario 4: OFF (FetchHttps carries an allow_* token) ==="
cp "$BASE/jwks.json" "$BASE/dir.json"
: > "$BASE/stub_requests.log"
render_conf "$STUB_ORIGIN" "" "$KID=$BOT" "enable,allow_self_signed"
start_nginx
# No warmer starts; give one the time it would have needed to fetch.
sleep "${OFF_WAIT_S:-35}"
expect_verdict "no key fetch, signed request stays unknown" valid "unknown"
if [ -n "$STUB_OK" ]; then
  n=$(grep -c "jwks.json" "$BASE/stub_requests.log" || true)
  if [ "$n" = "0" ]; then
    echo "PASS  the directory was not fetched"
  else
    echo "FAIL  the directory was fetched $n time(s)"
    fail=1
  fi
else
  echo "SKIP  stub request count skipped: needs an isolated network namespace"
fi
if grep -q "key-directory fetches are disabled for this server because FetchHttps has \"allow_self_signed\"" \
     "$BASE/logs/error.log"; then
  echo "PASS  the startup line names the option"
else
  echo "FAIL  no startup line naming the option"
  fail=1
fi
expect_stat "fetches off" web_bot_auth_key_directory_fetch_disabled 1
# A reload with the allow_* token removed turns fetches back on, and the
# statistic follows the configuration now loaded.
sed -i 's/FetchHttps "enable,allow_self_signed"/FetchHttps "enable"/' \
  "$BASE/nginx.conf"
"$NGINX" -t -c "$BASE/nginx.conf" -p "$BASE"
"$NGINX" -c "$BASE/nginx.conf" -p "$BASE" -s reload
sleep "${RELOAD_WAIT_S:-3}"
expect_stat "fetches on after a reload" web_bot_auth_key_directory_fetch_disabled 0
stop_nginx

echo "=== Scenario 5: ONE FETCH PER CACHE PATH (several workers) ==="
if [ -n "$STUB_OK" ]; then
  WORKERS="${WORKERS:-4}"
  CONF_WORKERS="$WORKERS"
  CONF_EXTRA="pagespeed SharedMemoryLocks on;"
  : > "$BASE/stub_requests.log"
  render_conf "$STUB_ORIGIN"
  start_nginx
  # Every worker's first attempt comes (1 + pid%30)s after it starts, all
  # well inside the 60 s refresh, so by now each worker has tried once.
  sleep "${SHARED_WAIT_S:-40}"
  expect_verdict "keys are warm on every worker" valid "$BOT, ed25519-verified"
  n=$(grep -c "jwks.json" "$BASE/stub_requests.log" || true)
  if [ "$n" = "1" ]; then
    echo "PASS  $WORKERS workers on one cache path fetched the directory once"
  else
    echo "FAIL  $WORKERS workers on one cache path fetched the directory $n time(s) (want 1)"
    echo "----- error.log tail -----"; tail -n 30 "$BASE/logs/error.log" 2>/dev/null || true
    fail=1
  fi
  stop_nginx
  CONF_WORKERS=1
  CONF_EXTRA=""
else
  echo "SKIP  scenario 5 skipped: needs an isolated network namespace"
fi

echo "=== Scenario 6: TWO DIRECTORIES (a list, each named by its host) ==="
if [ -n "$STUB_OK" ] && ip -o addr show | grep -q " $STUB2_ADDR/"; then
  cp "$BASE/dir_a.json" "$BASE/dir.json"
  start_stub2
  TWO_BOTS="a-key@$STUB_ADDR=BotA,$TP2=BotB,a-key@$STUB2_ADDR=WrongSource"
  for form in comma directives; do
    echo "--- 6 ($form) ---"
    if [ "$form" = comma ]; then
      CONF_DIRECTORIES="pagespeed WebBotAuthKeyDirectoryUrl \"$STUB_URL, $STUB2_URL\";"
    else
      CONF_DIRECTORIES="pagespeed WebBotAuthKeyDirectoryUrl $STUB_URL;
  pagespeed WebBotAuthKeyDirectoryUrl $STUB2_URL;"
    fi
    : > "$BASE/stub_requests.log"
    : > "$BASE/stub2_requests.log"
    render_conf "$STUB_ORIGIN,$STUB2_ORIGIN" "" "$TWO_BOTS"
    start_nginx
    # Wait until both directories are warm.
    for _ in $(seq 1 "$WARM_TIMEOUT_S"); do
      [ "$(verdict_of thumbprint || true)" = "BotB, ed25519-verified" ] &&
        [ "$(verdict_of a_key || true)" = "BotA, ed25519-verified" ] && break
      sleep 1
    done
    expect_verdict "kid-less key from the second directory, by thumbprint" thumbprint "BotB, ed25519-verified"
    expect_verdict "key from the first directory, entry names its host" a_key "BotA, ed25519-verified"
    expect_verdict "a kid only the first directory has" own_kid "unknown"
    n1=$(grep -c "jwks.json" "$BASE/stub_requests.log" || true)
    n2=$(grep -c "http-message-signatures-directory" "$BASE/stub2_requests.log" || true)
    if [ "$n1" = "1" ] && [ "$n2" = "1" ]; then
      echo "PASS  each directory was fetched once"
    else
      echo "FAIL  directory fetches: first $n1, second $n2 (want 1 and 1)"
      echo "----- error.log tail -----"; tail -n 30 "$BASE/logs/error.log" 2>/dev/null || true
      fail=1
    fi
    stop_nginx
  done

  echo "--- 6 (refused at load) ---"
  CONF_DIRECTORIES="pagespeed WebBotAuthDirectoryHost $DIR_HOST;
  pagespeed WebBotAuthKeyDirectoryUrl \"$STUB_URL,$STUB_URL\";"
  render_conf "$STUB_ORIGIN"
  if "$NGINX" -t -c "$BASE/nginx.conf" -p "$BASE" >"$BASE/t.log" 2>&1; then
    echo "FAIL  a list with one host twice was accepted"
    fail=1
  elif grep -q "lists two directories on host" "$BASE/t.log"; then
    echo "PASS  a list with one host twice is refused at load"
  else
    echo "FAIL  refused without the reason: $(tail -1 "$BASE/t.log")"
    fail=1
  fi
  CONF_DIRECTORIES=""
else
  echo "SKIP  scenario 6 skipped: needs an isolated network namespace"
fi

[ "$fail" -eq 0 ] && echo "WEBBOTAUTH WARM-FETCH SMOKE: PASS" || { echo "WEBBOTAUTH WARM-FETCH SMOKE: FAIL"; exit 1; }
