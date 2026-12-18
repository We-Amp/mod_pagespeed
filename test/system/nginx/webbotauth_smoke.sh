#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2024-2026 We-Amp B.V.

# AgentPass A1 live Day-0 smoke for the nginx Web-Bot-Auth wiring.
#
# Proves, against a RUNNING nginx loading ngx_pagespeed_module.so, that the
# observe-only RFC 9421 / Web Bot Auth verifier surfaces the right verdict in
# the $x_verified_bot variable (exposed here via `add_header X-Verified-Bot`):
#   1. a request with a VALID Ed25519 signature whose kid is an operator
#      verified bot      -> "testbot, ed25519-verified"
#   2. a request with NO signature + a spoofed bot User-Agent -> "human"
#   3. a request with a TAMPERED signature                    -> "unknown"
#   4. a SCANNER-PROBE-shaped signature: covered components
#      ("@authority" "signature-agent"), created/expires/nonce/
#      tag="web-bot-auth", plus a Signature-Agent request header
#                                              -> "testbot, ed25519-verified"
#   5. a valid-crypto signature with a NON-web-bot-auth tag   -> "human"
#      (not our material; classified as if unsigned)
#   6. the RFC 9421 section 4.1 intermediary case: a CDN-style signature on
#      the FIRST Signature-Input/Signature field lines and the tagged bot
#      signature on SECOND field lines -- only a wiring that ", "-joins
#      repeated lines (RFC 9110) can see it
#                                              -> "testbot, ed25519-verified"
#   7. a bare Signature header without Signature-Input        -> "unknown"
#      (fail-closed; e.g. draft-cavage/ActivityPub signers)
#   8. a signature over an ESCAPED wire path (/wba%2Dprobe) -- @path must
#      bind the raw request-target bytes, not nginx's decoded r->uri
#                                              -> "testbot, ed25519-verified"
#   9. a SAME-LINE multi-signature dictionary (CDN member + tagged member in
#      one Signature-Input/Signature line)     -> "testbot, ed25519-verified"
#  10. a warmed key whose kid is NOT in the verified-bot registry
#                                              -> "signed-agent"
#  11. an INDEX internal redirect (GET /dir/ -> /dir/index.html): classified
#      once, verdict header preserved, and -- asserted via the statistics
#      page -- each telemetry counter ticks EXACTLY ONCE per client
#      transaction across the whole run (internal redirects and repeated
#      phase entries never double-count).
#  12. "@authority": a non-default port and a trailing dot are part of it,
#      the default ports 80 and 443 are not, the host is lower-cased, and
#      an absolute-form request target wins over Host
#  13. the WebBotAuthBotDetection gate (default off). A signed request
#      presenting a stock browser User-Agent -- the case no user-agent list
#      can detect -- gets the instrumentation beacon on the DEFAULT server
#      (gate off: observe-only preserved) and does NOT get it on the
#      gate-on server. An UNSIGNED request with the same browser
#      User-Agent keeps the beacon even with the gate on, proving the gate
#      keys on the signature and not on the directive alone. A fourth probe
#      signs with the UNREGISTERED kid ("signed-agent" rather than
#      "<bot>, ed25519-verified") to cover the reader's other verdict branch.
#  14. WebBotAuthAcceptUnknownSigners (default off). A complete, current
#      signature whose kid no key source holds reads "unknown" on the default
#      server and "unverified" on the server that accepts unknown signers;
#      a tampered signature over a key we hold stays "unknown" there. With
#      WebBotAuthBotDetection on as well, the accepted unknown signer keeps
#      the beacon: acceptance grants nothing that needs a proven identity.
#      Both are counted in web_bot_auth_unknown_signer.
#
# Signatures are produced by //pagespeed/kernel/webbotauth:webbotauth_sign_tool,
# which uses the SAME serializer the verifier checks, so the bytes are
# bit-identical. The signer keypair is deterministic, so the committed-style
# JWKS is stable while each signature is minted fresh (within the verifier
# freshness window).
#
# REPRODUCE (inside the pagespeed1.1-dev container, repo mounted at /workspace):
#   bazel build --config=ci \
#     //pagespeed/nginx:ngx_pagespeed_module.so \
#     //pagespeed/kernel/webbotauth:webbotauth_sign_tool
#   bash test/system/nginx/webbotauth_smoke.sh
#
# Override the artifact locations with TOOL=, MOD=, NGINX=, PORT= if needed.
set -euo pipefail

WORKSPACE="${WORKSPACE:-/workspace}"
TOOL="${TOOL:-$WORKSPACE/bazel-bin/pagespeed/kernel/webbotauth/webbotauth_sign_tool}"
MOD="${MOD:-$WORKSPACE/bazel-bin/pagespeed/nginx/ngx_pagespeed_module.so}"
NGINX="${NGINX:-/usr/local/src/nginx/objs/nginx}"
PORT="${PORT:-8999}"
# Second server, identical except for `WebBotAuthBotDetection on` (check 13).
PORT2="${PORT2:-$((PORT + 10))}"
PORT3="${PORT3:-$((PORT + 20))}"
KID="${KID:-test-key-1}"
BOT="${BOT:-testbot}"
BASE="${BASE:-/tmp/wba_smoke}"

for f in "$TOOL" "$MOD" "$NGINX"; do
  [ -x "$f" ] || [ -f "$f" ] || { echo "MISSING: $f (build it first)"; exit 2; }
done

rm -rf "$BASE"
mkdir -p "$BASE"/{www,logs,cache,client_body_temp,proxy_temp,fastcgi_temp,uwsgi_temp,scgi_temp}
echo "ok" > "$BASE/www/wba-probe"
# Minimal HTML for the beacon-gate checks: add_instrumentation injects
# pagespeed.addInstrumentationInit(...) into it unless the client is
# classified as a bot.
printf '<html><head><title>b</title></head><body>probe</body></html>\n' \
  > "$BASE/www/beacon-probe.html"

# Operator key directory (signer public key) + fresh signed/tampered headers.
# The JWKS carries TWO kids over the same deterministic key: the registered
# verified-bot kid and an unregistered one (-> "signed-agent").
J1=$("$TOOL" --emit=jwks --kid="$KID")
J2=$("$TOOL" --emit=jwks --kid=unreg-kid)
K1=${J1#'{"keys":['}; K1=${K1%']}'}
K2=${J2#'{"keys":['}; K2=${K2%']}'}
printf '{"keys":[%s,%s]}' "$K1" "$K2" > "$BASE/jwks.json"
"$TOOL" --emit=headers --kid="$KID" --method=GET --authority=localhost --path=/wba-probe > "$BASE/valid.txt"
"$TOOL" --emit=headers --kid="$KID" --method=GET --authority=localhost --path=/wba-probe --tamper > "$BASE/tampered.txt"
V_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/valid.txt")
V_SIG=$(sed -n 's/^SIG=//p' "$BASE/valid.txt")
T_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/tampered.txt")
T_SIG=$(sed -n 's/^SIG=//p' "$BASE/tampered.txt")

# Scanner-probe shape: covered components ("@authority" "signature-agent"),
# created/expires/nonce/tag, and the Signature-Agent header the base covers
# (an sf-string, so the value INCLUDES the quotes).
NOW=$(date +%s)
SIG_AGENT='"https://keys.example.com/.well-known/http-message-signatures-directory"'
"$TOOL" --emit=headers --kid="$KID" --authority=localhost \
  --components=@authority,signature-agent \
  --field=signature-agent="$SIG_AGENT" \
  --created="$NOW" --expires=$((NOW + 300)) \
  --nonce=probe-nonce-smoke --tag=web-bot-auth > "$BASE/scanner.txt"
S_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/scanner.txt")
S_SIG=$(sed -n 's/^SIG=//p' "$BASE/scanner.txt")

# Valid crypto, but tagged for some OTHER signing scheme: not our material.
"$TOOL" --emit=headers --kid="$KID" --method=GET --authority=localhost \
  --path=/wba-probe --tag=other-protocol > "$BASE/othertag.txt"
O_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/othertag.txt")
O_SIG=$(sed -n 's/^SIG=//p' "$BASE/othertag.txt")

# CDN-style untagged member for the split-line intermediary case.
CDN_SIGINPUT='cdn=("@method");created=1;keyid="cdn-key";alg="rsa-v1_5-sha256"'
CDN_SIG='cdn=:QUJD:'

# Escaped wire path: %2D decodes to '-', so nginx serves /wba-probe while the
# raw request-target stays /wba%2Dprobe -- the signature is over the WIRE
# bytes and only an @path binding to the unparsed URI verifies it.
"$TOOL" --emit=headers --kid="$KID" --method=GET --authority=localhost \
  --path='/wba%2Dprobe' > "$BASE/escaped.txt"
E_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/escaped.txt")
E_SIG=$(sed -n 's/^SIG=//p' "$BASE/escaped.txt")

# Warmed key, kid NOT in the verified-bot registry -> "signed-agent".
"$TOOL" --emit=headers --kid=unreg-kid --authority=localhost \
  --components=@authority,signature-agent \
  --field=signature-agent="$SIG_AGENT" \
  --created="$NOW" --expires=$((NOW + 300)) --tag=web-bot-auth > "$BASE/unreg.txt"
U_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/unreg.txt")
U_SIG=$(sed -n 's/^SIG=//p' "$BASE/unreg.txt")

# A signer whose kid no configured key source holds (the same keypair, but
# neither its kid nor its thumbprint is "stranger-kid"); its Signature-Agent
# claims a host we do not know.
STRANGER_AGENT='"https://Stranger.Example/.well-known/http-message-signatures-directory"'
"$TOOL" --emit=headers --kid=stranger-kid --authority=localhost \
  --components=@authority,signature-agent \
  --field=signature-agent="$STRANGER_AGENT" \
  --created="$NOW" --expires=$((NOW + 300)) --tag=web-bot-auth > "$BASE/stranger.txt"
X_SIGINPUT=$(sed -n 's/^SIGINPUT=//p' "$BASE/stranger.txt")
X_SIG=$(sed -n 's/^SIG=//p' "$BASE/stranger.txt")

cat > "$BASE/nginx.conf" <<CONF
load_module $MOD;
worker_processes 1;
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
  pagespeed WebBotAuth on;
  pagespeed WebBotAuthTelemetry on;
  pagespeed WebBotAuthKeyDirectoryFile $BASE/jwks.json;
  pagespeed WebBotAuthVerifiedBots "$KID=$BOT";
  pagespeed StatisticsPath /ngx_pagespeed_statistics;

  server {
    listen 127.0.0.1:$PORT;
    server_name localhost;
    root $BASE/www;
    add_header X-Verified-Bot \$x_verified_bot always;
    # Statistics page for the counter-delta assertions. Needs its own
    # location: the catch-all's try_files would 404 it in precontent before
    # the pagespeed content handler could route it.
    location /ngx_pagespeed_statistics { }
    # Index resolution triggers an INTERNAL REDIRECT (/dir/ -> the index
    # file), re-entering the precontent phase -- the once-per-transaction
    # guard must keep the verdict and tick each counter exactly once.
    location /dir/ { index index.html; }
    # Beacon probe: add_instrumentation is scoped to this location so the
    # checks above keep seeing byte-identical responses.
    location = /beacon-probe.html {
      pagespeed EnableFilters add_instrumentation;
      try_files \$uri =404;
    }
    location / { try_files \$uri =404; }
  }

  # Same configuration, plus the opt-in gate. WebBotAuthBotDetection is
  # kServerScope, so this server block overrides the default-off value while
  # inheriting every other WebBotAuth setting from the http block above.
  server {
    listen 127.0.0.1:$PORT2;
    server_name localhost;
    root $BASE/www;
    pagespeed WebBotAuthBotDetection on;
    add_header X-Verified-Bot \$x_verified_bot always;
    location = /beacon-probe.html {
      pagespeed EnableFilters add_instrumentation;
      try_files \$uri =404;
    }
    location / { try_files \$uri =404; }
  }

  # Accepts unknown signers, with bot detection on as well.
  server {
    listen 127.0.0.1:$PORT3;
    server_name localhost;
    root $BASE/www;
    pagespeed WebBotAuthBotDetection on;
    pagespeed WebBotAuthAcceptUnknownSigners on;
    add_header X-Verified-Bot \$x_verified_bot always;
    # Statistics are per server block (UsePerVHostStatistics).
    location /ngx_pagespeed_statistics { }
    location = /beacon-probe.html {
      pagespeed EnableFilters add_instrumentation;
      try_files \$uri =404;
    }
    location / { try_files \$uri =404; }
  }
}
CONF

mkdir -p "$BASE/www/dir"
echo "indexed" > "$BASE/www/dir/index.html"

"$NGINX" -t -c "$BASE/nginx.conf" -p "$BASE"
"$NGINX" -c "$BASE/nginx.conf" -p "$BASE"
trap '"$NGINX" -c "$BASE/nginx.conf" -p "$BASE" -s stop 2>/dev/null || true' EXIT
sleep 1

verdict() {
  curl -fsS -D - -o /dev/null "$@" "http://127.0.0.1:$PORT/wba-probe" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}

# Verdict for an arbitrary URL (first arg), remaining args go to curl.
verdict_url() {
  local url="$1"; shift
  curl -fsS -D - -o /dev/null "$@" "http://127.0.0.1:$PORT$url" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}

# Read one counter off the pagespeed statistics page (a JSON document:
# {"variables": {"name": value, ...}}).
stat() {
  curl -fsS "http://127.0.0.1:$PORT/ngx_pagespeed_statistics" \
    | tr ',' '\n' | sed -n "s/.*\"$1\": *\([0-9][0-9]*\).*/\1/p" | head -1
}

# Fetch the beacon probe's BODY from a given port and report whether the
# instrumentation beacon is present. add_instrumentation is the most visible of
# the six bot-gated consumers: DetermineEnabled disables the filter outright for
# a bot, so the injected pagespeed.addInstrumentationInit(...) call disappears.
beacon() {  # beacon <port> [curl args...]
  local port="$1"; shift
  # No pipeline: `grep -q` exiting early would SIGPIPE curl, and under
  # `set -o pipefail` that reads as a failed fetch rather than a missing
  # beacon -- a false "absent" for the very thing being measured.
  local body
  body=$(curl -fsS "$@" "http://127.0.0.1:$port/beacon-probe.html")
  case "$body" in
    *addInstrumentationInit*) echo present ;;
    *) echo absent ;;
  esac
}

fail=0
check() {  # check <label> <expected> <actual>
  if [ "$3" = "$2" ]; then echo "PASS  $1 -> '$3'"; else echo "FAIL  $1 -> got '$3', want '$2'"; fail=1; fi
}

c1=$(verdict -H "Host: localhost" -H "User-Agent: TestBot/1.0" -H "Signature-Input: $V_SIGINPUT" -H "Signature: $V_SIG")
c2=$(verdict -H "Host: localhost" -H "User-Agent: GPTBot")
c3=$(verdict -H "Host: localhost" -H "User-Agent: TestBot/1.0" -H "Signature-Input: $T_SIGINPUT" -H "Signature: $T_SIG")
c4=$(verdict -H "Host: localhost" -H "User-Agent: RenderPeek-SignedAgentProbe/1.0" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")
c5=$(verdict -H "Host: localhost" -H "User-Agent: SomeOtherScheme/1.0" \
     -H "Signature-Input: $O_SIGINPUT" -H "Signature: $O_SIG")
# Repeated field lines: the CDN member on the FIRST Signature-Input/Signature
# lines, the tagged bot member on the SECOND (curl sends each -H verbatim as
# its own field line).
c6=$(verdict -H "Host: localhost" -H "User-Agent: RenderPeek-SignedAgentProbe/1.0" \
     -H "Signature-Agent: $SIG_AGENT" \
     -H "Signature-Input: $CDN_SIGINPUT" -H "Signature: $CDN_SIG" \
     -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")
c7=$(verdict -H "Host: localhost" -H "User-Agent: LegacySigner/1.0" -H "Signature: $V_SIG")
# Escaped wire path (signed over /wba%2Dprobe; nginx serves /wba-probe).
c8=$(verdict_url "/wba%2Dprobe" -H "Host: localhost" -H "User-Agent: TestBot/1.0" \
     -H "Signature-Input: $E_SIGINPUT" -H "Signature: $E_SIG")
# Same-line multi-signature dictionary: CDN member + tagged member in ONE line.
c9=$(verdict -H "Host: localhost" -H "User-Agent: RenderPeek-SignedAgentProbe/1.0" \
     -H "Signature-Agent: $SIG_AGENT" \
     -H "Signature-Input: $CDN_SIGINPUT, $S_SIGINPUT" \
     -H "Signature: $CDN_SIG, $S_SIG")
# Warmed key, unregistered kid.
c10=$(verdict -H "Host: localhost" -H "User-Agent: RenderPeek-SignedAgentProbe/1.0" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $U_SIGINPUT" -H "Signature: $U_SIG")
# Index internal redirect: /dir/ -> /dir/index.html re-enters the phase; the
# scanner-shaped signature (path-independent) must classify once and keep its
# verdict on the final response.
c11=$(verdict_url "/dir/" -H "Host: localhost" -H "User-Agent: RenderPeek-SignedAgentProbe/1.0" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")

check "valid-signature " "$BOT, ed25519-verified" "$c1"
check "no-signature    " "human"                  "$c2"
check "tampered-sig    " "unknown"                 "$c3"
check "scanner-probe   " "$BOT, ed25519-verified" "$c4"
check "other-tag       " "human"                  "$c5"
check "split-lines     " "$BOT, ed25519-verified" "$c6"
check "bare-signature  " "unknown"                 "$c7"
check "escaped-path    " "$BOT, ed25519-verified" "$c8"
check "same-line-multi " "$BOT, ed25519-verified" "$c9"
check "unregistered-kid" "signed-agent"           "$c10"
check "index-redirect  " "$BOT, ed25519-verified" "$c11"

# Counter deltas over the whole run (worker_processes 1, fresh statistics):
# verified/signed-agent verdicts: c1, c4, c6, c8, c9, c10, c11 = 7 -- the
# index-redirect transaction counts ONCE despite re-entering the phase.
# other-signature verdicts: c5 = 1.
V_COUNT=$(stat web_bot_auth_verified_signed_requests)
O_COUNT=$(stat web_bot_auth_other_signature_requests)
check "verified-counter" "7" "${V_COUNT:-unreadable}"
check "other-counter   " "1" "${O_COUNT:-unreadable}"

# "@authority" (RFC 9421 section 2.2.3), after the counters were read: the
# host lower-cased, the default ports 80 and 443 dropped, any other port
# and a trailing dot kept as sent. nginx picks the server by host alone, so
# every Host below reaches the same server.
signed_for() {  # signed_for <authority>: "<Signature-Input>|<Signature>"
  "$TOOL" --emit=headers --kid="$KID" --method=GET --authority="$1" \
    --path=/wba-probe > "$BASE/authority.txt"
  echo "$(sed -n 's/^SIGINPUT=//p' "$BASE/authority.txt")|$(sed -n 's/^SIG=//p' "$BASE/authority.txt")"
}
authority_verdict() {  # authority_verdict <signed authority> [curl args...]
  local pair; pair=$(signed_for "$1"); shift
  verdict -H "User-Agent: TestBot/1.0" -H "Signature-Input: ${pair%%|*}" \
    -H "Signature: ${pair#*|}" "$@"
}
a1=$(authority_verdict "localhost:8443" -H "Host: localhost:8443")
a2=$(authority_verdict "localhost"      -H "Host: localhost:8443")
a3=$(authority_verdict "localhost"      -H "Host: localhost:443")
a4=$(authority_verdict "localhost:8443" -H "Host: LocalHost:8443")
a5=$(authority_verdict "localhost."     -H "Host: localhost.")
a6=$(authority_verdict "localhost"      -H "Host: localhost.")
# Absolute-form request target: its authority wins over Host.
a7=$(authority_verdict "localhost:8443" -H "Host: other.example" \
     --request-target "http://localhost:8443/wba-probe")
check "authority-port      " "$BOT, ed25519-verified" "$a1"
check "authority-no-port   " "unknown"                 "$a2"
check "authority-443       " "$BOT, ed25519-verified" "$a3"
check "authority-case      " "$BOT, ed25519-verified" "$a4"
check "authority-dot       " "$BOT, ed25519-verified" "$a5"
check "authority-no-dot    " "unknown"                 "$a6"
check "authority-absolute  " "$BOT, ed25519-verified" "$a7"

# WebBotAuthBotDetection gate. All three requests present the SAME stock
# browser User-Agent, so the user-agent heuristic alone classifies every one of
# them as human; only the signature can tell b1/b2 apart from b3.
CHROME_UA="Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/121.0.0.0 Safari/537.36"
# Warm-up: wait until the default (gate-off) server emits the beacon for an
# ordinary unsigned browser request, so the three measurements below cannot
# race a cold pagespeed start. Unsigned, so it perturbs no counter (and the
# counters were read above regardless).
for _ in 1 2 3 4 5 6 7 8 9 10; do
  [ "$(beacon "$PORT" -H "Host: localhost" -H "User-Agent: $CHROME_UA")" = present ] && break
  sleep 1
done

# Signed, gate OFF (default server): observe-only, so the beacon is still
# emitted. This is the assertion that pins the default.
b1=$(beacon "$PORT" -H "Host: localhost" -H "User-Agent: $CHROME_UA" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")
# Signed, gate ON: classified as an automated client despite the browser
# User-Agent, so the filter is disabled and the beacon is gone.
b2=$(beacon "$PORT2" -H "Host: localhost" -H "User-Agent: $CHROME_UA" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")
# UNSIGNED, gate ON: no verdict to act on, so nothing changes -- the gate keys
# on a verified signature, never on the directive by itself.
b3=$(beacon "$PORT2" -H "Host: localhost" -H "User-Agent: $CHROME_UA")
# Signed with the UNREGISTERED kid, gate ON: verdict "signed-agent", not
# "<bot>, ed25519-verified". Exercises the OTHER branch of the verdict reader --
# b2 above only covers the verified-bot suffix -- and pins that an unregistered
# but cryptographically valid signer is treated as an automated client too.
b4=$(beacon "$PORT2" -H "Host: localhost" -H "User-Agent: $CHROME_UA" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $U_SIGINPUT" -H "Signature: $U_SIG")

check "gate-off-signed " "present" "$b1"
check "gate-on-signed  " "absent"  "$b2"
check "gate-on-unsigned" "present" "$b3"
check "gate-on-unregkid" "absent"  "$b4"

# --- 14. WebBotAuthAcceptUnknownSigners --------------------------------------
verdict_port() {  # verdict_port <port> [curl args...]
  local port="$1"; shift
  curl -fsS -D - -o /dev/null "$@" "http://127.0.0.1:$port/wba-probe" \
    | awk -F': ' 'tolower($1)=="x-verified-bot"{print $2}' | tr -d '\r'
}
stat_port() {  # stat_port <port> <name>
  curl -fsS "http://127.0.0.1:$1/ngx_pagespeed_statistics" \
    | tr ',' '\n' | sed -n "s/.*\"$2\": *\([0-9][0-9]*\).*/\1/p" | head -1
}
UNKNOWN_BEFORE=$(stat web_bot_auth_unknown_signer)
UNKNOWN3_BEFORE=$(stat_port "$PORT3" web_bot_auth_unknown_signer)
x1=$(verdict_port "$PORT" -H "Host: localhost" -H "User-Agent: StrangerBot/1.0" \
     -H "Signature-Agent: $STRANGER_AGENT" -H "Signature-Input: $X_SIGINPUT" -H "Signature: $X_SIG")
x2=$(verdict_port "$PORT3" -H "Host: localhost" -H "User-Agent: StrangerBot/1.0" \
     -H "Signature-Agent: $STRANGER_AGENT" -H "Signature-Input: $X_SIGINPUT" -H "Signature: $X_SIG")
x3=$(verdict_port "$PORT3" -H "Host: localhost" -H "User-Agent: TestBot/1.0" \
     -H "Signature-Input: $T_SIGINPUT" -H "Signature: $T_SIG")
x4=$(verdict_port "$PORT3" -H "Host: localhost" -H "User-Agent: TestBot/1.0" \
     -H "Signature-Input: $V_SIGINPUT" -H "Signature: $V_SIG")
for _ in 1 2 3 4 5 6 7 8 9 10; do
  [ "$(beacon "$PORT3" -H "Host: localhost" -H "User-Agent: $CHROME_UA")" = present ] && break
  sleep 1
done
b5=$(beacon "$PORT3" -H "Host: localhost" -H "User-Agent: $CHROME_UA" \
     -H "Signature-Agent: $STRANGER_AGENT" -H "Signature-Input: $X_SIGINPUT" -H "Signature: $X_SIG")
b6=$(beacon "$PORT3" -H "Host: localhost" -H "User-Agent: $CHROME_UA" \
     -H "Signature-Agent: $SIG_AGENT" -H "Signature-Input: $S_SIGINPUT" -H "Signature: $S_SIG")
UNKNOWN_AFTER=$(stat web_bot_auth_unknown_signer)
UNKNOWN3_AFTER=$(stat_port "$PORT3" web_bot_auth_unknown_signer)

check "unknown-signer-off      " "unknown"                "$x1"
check "unknown-signer-accepted " "unverified"             "$x2"
check "accept-tampered         " "unknown"                "$x3"
check "accept-valid            " "$BOT, ed25519-verified" "$x4"
check "accept-no-bot-detection " "present"                "$b5"
check "accept-verified-detected" "absent"                 "$b6"
# Counted with the option off (x1) and on (x2, b5).
check "unknown-signer-count-off" "1" \
  "$(( ${UNKNOWN_AFTER:-0} - ${UNKNOWN_BEFORE:-0} ))"
check "unknown-signer-count-on " "2" \
  "$(( ${UNKNOWN3_AFTER:-0} - ${UNKNOWN3_BEFORE:-0} ))"

[ "$fail" -eq 0 ] && echo "WEBBOTAUTH SMOKE: PASS" || { echo "WEBBOTAUTH SMOKE: FAIL"; exit 1; }
