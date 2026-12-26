#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.

"""Web Bot Auth (RFC 9421) on Apache and nginx, against a running server.

Uses the name-based hosts of the "webbotauth" lane fixture:

  webbotauth.example.com      WebBotAuth on, a local key file, telemetry on,
                              the counter endpoint in public mode
  webbotauth-names.example.com  the same with another name for the same key
  webbotauth-bd.example.com   the same plus WebBotAuthBotDetection
  webbotauth-accept.example.com  the same plus WebBotAuthAcceptUnknownSigners
  webbotauth-off.example.com  the same without Web Bot Auth

Each sends the verdict (X_VERIFIED_BOT on Apache, $x_verified_bot on nginx)
back as X-Verified-Bot when it is set. The test
signs its own requests with two fixed Ed25519 test keys whose public halves
the fixture's key file holds: test-key-1 (verified-bot entry "testbot") and
unreg-kid (in no entry). It covers the verdicts, the internal redirect
(classified and counted once, the verdict still set), the agent class, the
bot-detection gate, the counter endpoint, and that a server with Web Bot
Auth off is unchanged.
"""

import base64
import hashlib
import http.client
import json
import os
import socket
import time
from typing import Dict, Optional

import pytest

from pagespeed_test_framework import VhostClient

ON_HOST = "webbotauth.example.com"
NAMES_HOST = "webbotauth-names.example.com"
BD_HOST = "webbotauth-bd.example.com"
ACCEPT_HOST = "webbotauth-accept.example.com"
OFF_HOST = "webbotauth-off.example.com"
PAGE = "/webbotauth/page.html"
REDIRECT = "/webbotauth/redirect.html"
COUNTER = "/.well-known/webbotauth-counter"
VERIFIED = "testbot, ed25519-verified"
BROWSER = ("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) "
           "Chrome/131.0.0.0 Safari/537.36")
BEACON = "addInstrumentationInit"
STATS = ("web_bot_auth_verified_signed_requests", "daemon_html_agent_class_c1")

# RFC 8032 section 7.1, test 1: the secret key of test-key-1.
KEY_1 = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
# The secret key of unreg-kid.
KEY_UNREG = bytes(range(32))

# --- Ed25519 (RFC 8032), signing only; test keys, not constant time -------
_P = 2**255 - 19
_L = 2**252 + 27742317777372353535851937790883648493
_D = -121665 * pow(121666, _P - 2, _P) % _P


def _add(a, b):
    x1, y1, z1, t1 = a
    x2, y2, z2, t2 = b
    e = (y1 - x1) * (y2 - x2) % _P
    f = (y1 + x1) * (y2 + x2) % _P
    g = 2 * t1 * t2 * _D % _P
    h = 2 * z1 * z2 % _P
    return ((f - e) * (h - g) % _P, (h + g) * (f + e) % _P,
            (h - g) * (h + g) % _P, (f - e) * (f + e) % _P)


def _mul(s, p):
    q = (0, 1, 1, 0)
    while s:
        if s & 1:
            q = _add(q, p)
        p = _add(p, p)
        s >>= 1
    return q


def _encode(p):
    x, y, z, _ = p
    zi = pow(z, _P - 2, _P)
    x, y = x * zi % _P, y * zi % _P
    return (y | ((x & 1) << 255)).to_bytes(32, "little")


def _base_point():
    y = 4 * pow(5, _P - 2, _P) % _P
    x2 = (y * y - 1) * pow(_D * y * y + 1, _P - 2, _P) % _P
    x = pow(x2, (_P + 3) // 8, _P)
    if (x * x - x2) % _P:
        x = x * pow(2, (_P - 1) // 4, _P) % _P
    if x & 1:
        x = _P - x
    return (x, y, 1, x * y % _P)


_G = _base_point()


def _sha512_int(data: bytes) -> int:
    return int.from_bytes(hashlib.sha512(data).digest(), "little")


def ed25519_sign(secret: bytes, message: bytes) -> bytes:
    digest = hashlib.sha512(secret).digest()
    a = int.from_bytes(digest[:32], "little")
    a &= (1 << 254) - 8
    a |= 1 << 254
    public = _encode(_mul(a, _G))
    r = _sha512_int(digest[32:] + message) % _L
    big_r = _encode(_mul(r, _G))
    s = (r + _sha512_int(big_r + public + message) * a) % _L
    return big_r + s.to_bytes(32, "little")


def test_signer_matches_rfc8032():
    assert ed25519_sign(KEY_1, b"").hex() == (
        "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8"
        "821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b")


# --- RFC 9421 -------------------------------------------------------------

def signed_headers(authority: str, kid: str = "test-key-1", secret: bytes = KEY_1,
                   tamper: bool = False, method: Optional[str] = None) -> Dict[str, str]:
    """Signature-Input and Signature over ("@authority"), web-bot-auth.

    With `method`, over ("@authority" "@method").
    """
    created = int(time.time()) - 5
    covered = '"@authority"' + (' "@method"' if method else "")
    params = (f'({covered});created={created};expires={created + 300}'
              f';keyid="{kid}";alg="ed25519";tag="web-bot-auth"')
    base = (f'"@authority": {authority}\n' + (f'"@method": {method}\n' if method else "")
            + f'"@signature-params": {params}')
    signature = bytearray(ed25519_sign(secret, base.encode()))
    if tamper:
        signature[0] ^= 1
    return {
        "Signature-Input": f"sig1={params}",
        "Signature": f"sig1=:{base64.b64encode(bytes(signature)).decode()}:",
    }


_STATS_ARGS: Dict[str, object] = {}


@pytest.fixture(autouse=True)
def _stats_args(server_config):
    _STATS_ARGS["stats_path"] = server_config.stats_path
    _STATS_ARGS["stats_enabled"] = server_config.stats_enabled
    # With PageSpeed=off nginx does not serve its statistics page.
    _STATS_ARGS["disable_pagespeed"] = not server_config.is_nginx


def _site(host: str) -> VhostClient:
    return VhostClient(host, "localhost", int(os.environ["PAGESPEED_SECONDARY_PORT"]))


def _stats() -> Dict[str, int]:
    path = str(_STATS_ARGS["stats_path"]).replace("statistics", "global_statistics")
    got = _site(ON_HOST).get_statistics(
        stats_path=path, disable_pagespeed=bool(_STATS_ARGS["disable_pagespeed"]))
    return {name: got[name] for name in STATS}


def _fetch(host: str, path: str, headers: Optional[Dict[str, str]] = None,
           user_agent: str = "TestBot/1.0"):
    request_headers = {"User-Agent": user_agent}
    request_headers.update(headers or {})
    # A fresh query each time, so no cache answers for the module.
    response = _site(host).get(f"{path}?wba={time.time()}", headers=request_headers)
    assert response.status == 200, (host, path, response.status)
    return response


def _verdict(response) -> Optional[str]:
    return response.header("X-Verified-Bot") or None


def _counted(fn):
    """Runs fn() and returns (its result, the statistics' deltas)."""
    if not _STATS_ARGS["stats_enabled"]:
        return fn(), None
    before = _stats()
    result = fn()
    after = _stats()
    return result, {name: after[name] - before[name] for name in STATS}


@pytest.mark.requires_fixture("webbotauth")
class TestWebBotAuth:
    def test_a_verified_bot(self):
        response, deltas = _counted(
            lambda: _fetch(ON_HOST, PAGE, signed_headers(ON_HOST)))
        assert _verdict(response) == VERIFIED
        if deltas is not None:
            assert deltas == {"web_bot_auth_verified_signed_requests": 1,
                              "daemon_html_agent_class_c1": 1}

    def test_a_signed_agent(self):
        response = _fetch(ON_HOST, PAGE,
                          signed_headers(ON_HOST, kid="unreg-kid", secret=KEY_UNREG))
        assert _verdict(response) == "signed-agent"

    def test_unsigned_is_human(self):
        response, deltas = _counted(lambda: _fetch(ON_HOST, PAGE, user_agent="GPTBot"))
        assert _verdict(response) == "human"
        if deltas is not None:
            assert deltas["web_bot_auth_verified_signed_requests"] == 0

    def test_a_tampered_signature_is_unknown(self):
        response, deltas = _counted(
            lambda: _fetch(ON_HOST, PAGE, signed_headers(ON_HOST, tamper=True)))
        assert _verdict(response) == "unknown"
        if deltas is not None:
            assert deltas == {"web_bot_auth_verified_signed_requests": 0,
                              "daemon_html_agent_class_c1": 0}

    def test_another_authority_is_unknown(self):
        response = _fetch(ON_HOST, PAGE, signed_headers("other.example.com"))
        assert _verdict(response) == "unknown"

    def test_an_internal_redirect_is_classified_and_counted_once(self):
        response, deltas = _counted(
            lambda: _fetch(ON_HOST, REDIRECT, signed_headers(ON_HOST)))
        # The page the redirect landed on.
        assert "probe" in response.text
        assert _verdict(response) == VERIFIED
        if deltas is not None:
            assert deltas == {"web_bot_auth_verified_signed_requests": 1,
                              "daemon_html_agent_class_c1": 1}

    @pytest.mark.parametrize("path", [
        "/webbotauth/loc.html",         # rewrite ... last in a location; RewriteRule [PT]
        "/webbotauth/break.html",       # rewrite ... break; RewriteRule [END]
        "/webbotauth/front/some/page",  # try_files ... /index.php; FallbackResource
        "/webbotauth/ssi.html",         # an included subrequest
        pytest.param("/webbotauth/named/page", marks=pytest.mark.nginx_only),
        pytest.param("/webbotauth/mirrored.html", marks=pytest.mark.nginx_only),
    ])
    def test_every_way_to_another_url_counts_once(self, path):
        response, deltas = _counted(lambda: _fetch(ON_HOST, path, signed_headers(ON_HOST)))
        assert "probe" in response.text
        assert "<!--#include" not in response.text
        assert _verdict(response) == VERIFIED
        if deltas is not None:
            assert deltas == {"web_bot_auth_verified_signed_requests": 1,
                              "daemon_html_agent_class_c1": 1}

    def test_a_denied_post_is_verified_with_its_own_method(self):
        # nginx refuses it before the classifier's phase, and serves the error
        # document with GET; the signature covers the client's method.
        headers = dict(signed_headers(ON_HOST, method="POST"), **{"User-Agent": "TestBot/1.0"})
        response, deltas = _counted(lambda: _site(ON_HOST).post(
            f"/webbotauth/denied.html?wba={time.time()}", data=b"x=1", headers=headers))
        assert response.status == 403
        assert "probe" in response.text
        assert _verdict(response) == VERIFIED
        if deltas is not None:
            assert deltas["web_bot_auth_verified_signed_requests"] == 1

    @pytest.mark.parametrize("path", [
        "/webbotauth/missing.html",
        "/webbotauth/gone.html",  # rewritten to a page that is missing
    ])
    def test_an_error_document_carries_the_client_verdict(self, path):
        # The server answers a missing page with a local error page, an
        # internal redirect of its own: it carries the client request's
        # verdict, counted once, and an unsigned client's is "human".
        def fetch(headers):
            return _site(ON_HOST).get(f"{path}?wba={time.time()}",
                                      headers=dict(headers, **{"User-Agent": "TestBot/1.0"}))
        response, deltas = _counted(lambda: fetch(signed_headers(ON_HOST)))
        assert response.status == 404
        assert "probe" in response.text
        assert _verdict(response) == VERIFIED
        if deltas is not None:
            assert deltas["web_bot_auth_verified_signed_requests"] == 1
        unsigned = fetch({})
        assert unsigned.status == 404
        assert _verdict(unsigned) == "human"

    @pytest.mark.nginx_only
    @pytest.mark.parametrize("request_line, status", [
        (b"G@T /webbotauth/page.html HTTP/1.1", 400),
        (b"GET /" + b"a" * 60000 + b" HTTP/1.1", 414),
    ], ids=["bad method", "long URL"])
    def test_a_request_nginx_cannot_parse(self, request_line, status):
        # Its error document runs the classifier with no request line read, or
        # half of one, and no header list.
        with socket.create_connection(
                ("127.0.0.2", int(os.environ["PAGESPEED_SECONDARY_PORT"])), timeout=30) as conn:
            conn.sendall(request_line + b"\r\nHost: " + ON_HOST.encode() + b"\r\n\r\n")
            answer = b""
            try:
                while chunk := conn.recv(65536):
                    answer += chunk
            except ConnectionResetError:
                pass  # nginx closes with part of the long request unread.
        head, _, body = answer.partition(b"\r\n\r\n")
        assert head.startswith(b"HTTP/1.1 %d " % status), head
        assert b"x-verified-bot: human" in head.lower()
        assert b"probe" in body

    @pytest.mark.nginx_only
    def test_a_signed_request_with_two_hosts(self):
        # Refused with 400 after its header lines were read.
        def fetch():
            conn = http.client.HTTPConnection(
                "localhost", int(os.environ["PAGESPEED_SECONDARY_PORT"]), timeout=30)
            conn.putrequest("GET", f"http://{ON_HOST}{PAGE}", skip_host=True)
            for name, value in signed_headers(ON_HOST).items():
                conn.putheader(name, value)
            conn.putheader("Host", ON_HOST)
            conn.putheader("Host", ON_HOST)
            conn.endheaders()
            response = conn.getresponse()
            body = response.read()
            conn.close()
            return response, body
        (response, body), deltas = _counted(fetch)
        assert response.status == 400
        assert b"probe" in body
        assert response.getheader("X-Verified-Bot") == VERIFIED
        if deltas is not None:
            assert deltas["web_bot_auth_verified_signed_requests"] == 1

    def test_each_request_on_a_kept_alive_connection_has_its_own_verdict(self):
        conn = http.client.HTTPConnection(
            "localhost", int(os.environ["PAGESPEED_SECONDARY_PORT"]), timeout=30)
        try:
            verdicts = []
            sock = None
            for headers in (signed_headers(ON_HOST), {},
                            signed_headers(ON_HOST, tamper=True),
                            signed_headers(ON_HOST, kid="unreg-kid", secret=KEY_UNREG)):
                conn.request("GET", f"http://{ON_HOST}{PAGE}?wba={time.time()}",
                             headers=dict(headers, **{"Host": ON_HOST,
                                                      "User-Agent": "TestBot/1.0"}))
                response = conn.getresponse()
                response.read()
                assert response.status == 200
                # One connection throughout.
                assert sock is None or conn.sock is sock
                sock = conn.sock
                verdicts.append(response.getheader("X-Verified-Bot"))
            assert verdicts == [VERIFIED, "human", "unknown", "signed-agent"]
        finally:
            conn.close()

    def test_off_is_unchanged(self):
        response, deltas = _counted(
            lambda: _fetch(OFF_HOST, PAGE, signed_headers(OFF_HOST), user_agent=BROWSER))
        assert _verdict(response) is None
        assert BEACON in response.text
        if deltas is not None:
            assert deltas == {"web_bot_auth_verified_signed_requests": 0,
                              "daemon_html_agent_class_c1": 0}

    def test_bot_detection_is_off_by_default(self):
        response = _fetch(ON_HOST, PAGE, signed_headers(ON_HOST), user_agent=BROWSER)
        assert _verdict(response) == VERIFIED
        assert BEACON in response.text

    def test_bot_detection_takes_a_verified_signature_as_a_bot(self):
        signed = _fetch(BD_HOST, PAGE, signed_headers(BD_HOST), user_agent=BROWSER)
        assert _verdict(signed) == VERIFIED
        assert BEACON not in signed.text
        agent = _fetch(BD_HOST, PAGE,
                       signed_headers(BD_HOST, kid="unreg-kid", secret=KEY_UNREG),
                       user_agent=BROWSER)
        assert _verdict(agent) == "signed-agent"
        assert BEACON not in agent.text
        # Unsigned, or a signature that fails: no opinion, the beacon stays.
        assert BEACON in _fetch(BD_HOST, PAGE, user_agent=BROWSER).text
        failed = _fetch(BD_HOST, PAGE, signed_headers(BD_HOST, tamper=True),
                        user_agent=BROWSER)
        assert _verdict(failed) == "unknown"
        assert BEACON in failed.text

    @pytest.mark.parametrize("path", [
        REDIRECT, "/webbotauth/loc.html", "/webbotauth/break.html", "/webbotauth/front/some/page"])
    def test_bot_detection_takes_the_signature_after_a_rewrite(self, path):
        signed = _fetch(BD_HOST, path, signed_headers(BD_HOST), user_agent=BROWSER)
        assert "probe" in signed.text
        assert BEACON not in signed.text
        assert BEACON in _fetch(BD_HOST, path, user_agent=BROWSER).text

    @pytest.mark.nginx_only
    def test_bot_detection_after_a_rewrite_where_no_header_shows_the_verdict(self):
        # A header with $x_verified_bot computes a missing verdict in time for
        # bot detection, which would hide that the classifier skipped it.
        path = "/webbotauth/unshown.html"
        signed = _fetch(BD_HOST, path, signed_headers(BD_HOST), user_agent=BROWSER)
        assert signed.header("X-Test-Vhost") == "quiet"
        assert _verdict(signed) is None
        assert "probe" in signed.text
        assert BEACON not in signed.text
        assert BEACON in _fetch(BD_HOST, path, user_agent=BROWSER).text

    def test_the_public_counter_endpoint(self):
        _fetch(ON_HOST, PAGE, signed_headers(ON_HOST))
        response = _site(ON_HOST).get(COUNTER)
        assert response.status == 200
        assert response.header("Content-Type") == "application/json"
        assert response.header("Cache-Control") == "public, max-age=300"
        doc = json.loads(response.text)
        # The coarse document: tiers, registered signers only, no instance
        # identity.
        assert doc["verified_total"] != "0"
        assert {"name": "testbot"}.items() <= doc["by_signer"][0].items()
        assert "since" not in doc and "boot_id" not in doc
        head = _site(ON_HOST).head(COUNTER)
        assert head.status == 200 and not head.body
        # A wrong token is the coarse document too.
        wrong = _site(ON_HOST).get(COUNTER, headers={"Authorization": "Bearer wrong"})
        assert "boot_id" not in json.loads(wrong.text)

    def test_each_host_names_the_signers_of_its_own_list(self):
        _fetch(ON_HOST, PAGE, signed_headers(ON_HOST))
        conn = http.client.HTTPConnection(
            "localhost", int(os.environ["PAGESPEED_SECONDARY_PORT"]), timeout=30)
        try:
            # One right after the other on one connection, so in one process.
            for host in (ON_HOST, NAMES_HOST, NAMES_HOST, ON_HOST, NAMES_HOST, ON_HOST):
                conn.request("GET", COUNTER, headers={"Host": host})
                doc = json.loads(conn.getresponse().read())
                names = [signer["name"] for signer in doc["by_signer"]]
                assert names == ["testbot" if host == ON_HOST else "otherbot"], host
        finally:
            conn.close()

    def test_a_signer_no_key_source_knows(self):
        def fetch(host):
            return _fetch(host, PAGE,
                          signed_headers(host, kid="nobody-kid", secret=KEY_UNREG))
        assert _verdict(fetch(ON_HOST)) == "unknown"
        assert _verdict(fetch(ACCEPT_HOST)) == "unverified"
        # A signature that fails against a known key gets nothing from it.
        assert _verdict(_fetch(ACCEPT_HOST, PAGE,
                               signed_headers(ACCEPT_HOST, tamper=True))) == "unknown"

    def test_the_signers_page_of_the_admin(self, server_config):
        def signers():
            path = f"{server_config.global_admin_path}/web_bot_auth_signers"
            response = _site(ON_HOST).get(path)
            assert response.status == 200, response.text
            return json.loads(response.text)

        def testbot(doc):
            return sum(s["count"] for s in doc["signers"] if s.get("name") == "testbot")

        _fetch(ON_HOST, PAGE, signed_headers(ON_HOST))
        before = signers()
        assert before["counting"] and before["exact"], before
        _fetch(ON_HOST, PAGE, signed_headers(ON_HOST))
        _fetch(ON_HOST, PAGE, signed_headers(ON_HOST, kid="nobody-kid", secret=KEY_UNREG))
        after = signers()
        assert testbot(after) == testbot(before) + 1
        assert after["unknown_signer_total"] == before["unknown_signer_total"] + 1

    def test_no_counter_endpoint_where_its_mode_is_off(self):
        assert _site(BD_HOST).get(COUNTER).status == 404
        assert _site(OFF_HOST).get(COUNTER).status == 404


if __name__ == "__main__":
    raise SystemExit(pytest.main([__file__, "-v"]))
