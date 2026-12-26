#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Writes wba_conformance.json, the Web Bot Auth conformance vectors.

The signed vectors are minted by //pagespeed/kernel/webbotauth:
webbotauth_sign_tool at a fixed time, so the file is reproducible: the
keypair is deterministic and Ed25519 signatures are too. The cases follow
test/system/nginx/webbotauth_smoke.sh, plus the RFC 9421 Appendix B.2.6
Ed25519 example: once as published (no web-bot-auth tag, so another
scheme's material) and once re-signed with the RFC's test key and the tag,
so it verifies.

Usage:
  bazel build //pagespeed/kernel/webbotauth:webbotauth_sign_tool
  python3 make_wba_conformance.py \\
      bazel-bin/pagespeed/kernel/webbotauth/webbotauth_sign_tool \\
      > test/pagespeed/kernel/webbotauth/testdata/wba_conformance.json
"""

import json
import subprocess
import sys

CREATED = 1765000000
EXPIRES = CREATED + 300
NOW = CREATED + 60
KID = "test-key-1"
BOT = "testbot"
SIG_AGENT = ('"https://keys.example.com/.well-known/'
             'http-message-signatures-directory"')

# RFC 9421 Appendix B.2.6: the test request signed with test-key-ed25519.
# The signature has no web-bot-auth tag, so it is another scheme's material.
RFC_B26_INPUT = ('sig-b26=("date" "@method" "@path" "@authority" '
                 '"content-type" "content-length");created=1618884473'
                 ';keyid="test-key-ed25519"')
RFC_B26_SIG = ('sig-b26=:wqcAqbmYJ2ji2glfAMaRy4gruYYnx2nEFN2HN6jrnDnQCK1u02Gb'
               '04v9EDgwUPiu4A0w6vuQv5lIp5WPpBKRCw==:')

# RFC 9421 Appendix B.1.4: test-key-ed25519 (the private key "d" is the
# seed, "x" the public key it derives).
RFC_KEY_ID = "test-key-ed25519"
RFC_KEY_D = "n4Ni-HpISpVObnQMW0wOhCKROaIKqKtW_2ZYb2p9KcU"
RFC_KEY_X = "JrQLj5P_89iXES9-vFgrIy29clF9CC_oPPsw3c5D0bs"

CDN_INPUT = 'cdn=("@method");created=1;keyid="cdn-key";alg="rsa-v1_5-sha256"'
CDN_SIG = "cdn=:QUJD:"


def run(tool, *args):
  return subprocess.run([tool, *args], check=True, capture_output=True,
                        text=True).stdout


def sign(tool, *args, created=CREATED, expires=EXPIRES):
  out = run(tool, "--emit=headers", f"--created={created}",
            f"--expires={expires}", *args)
  fields = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
  return fields["SIGINPUT"], fields["SIG"]


def jwks(tool):
  keys = []
  for kid in (KID, "unreg-kid"):
    doc = json.loads(run(tool, "--emit=jwks", f"--kid={kid}"))
    keys.extend(doc["keys"])
  rfc = json.loads(run(tool, "--emit=jwks", f"--kid={RFC_KEY_ID}",
                       f"--seed={RFC_KEY_D}"))["keys"]
  if rfc[0]["x"] != RFC_KEY_X:
    raise SystemExit("the RFC 9421 test key did not derive its published x")
  keys.extend(rfc)
  return json.dumps({"keys": keys}, separators=(",", ":"))


def vector(name, headers, verdict, reason, label=None, other=False,
           method="GET", authority="localhost", wire_path="/wba-probe",
           authority_source="host"):
  return {
      "name": name,
      "method": method,
      "authority": authority,
      "authority_source": authority_source,
      "wire_path": wire_path,
      "headers": [list(h) for h in headers],
      "verdict": verdict,
      "label": label or verdict,
      "other_signature": other,
      "reason": reason,
  }


def main():
  tool = sys.argv[1]
  verified = f"{BOT}, ed25519-verified"
  basic = ["--method=GET", "--authority=localhost", "--path=/wba-probe"]
  v_in, v_sig = sign(tool, f"--kid={KID}", *basic)
  t_in, t_sig = sign(tool, f"--kid={KID}", *basic, "--tamper")
  scanner = ["--authority=localhost", "--components=@authority,signature-agent",
             f"--field=signature-agent={SIG_AGENT}"]
  s_in, s_sig = sign(tool, f"--kid={KID}", *scanner, "--nonce=probe-nonce",
                     "--tag=web-bot-auth")
  o_in, o_sig = sign(tool, f"--kid={KID}", *basic, "--tag=other-protocol")
  e_in, e_sig = sign(tool, f"--kid={KID}", "--method=GET",
                     "--authority=localhost", "--path=/wba%2Dprobe")
  u_in, u_sig = sign(tool, "--kid=unreg-kid", *scanner, "--tag=web-bot-auth")
  x_in, x_sig = sign(tool, f"--kid={KID}", *basic, created=CREATED - 7200,
                     expires=CREATED - 3600)
  n_in, n_sig = sign(tool, "--kid=absent-kid", *basic)
  na_in, na_sig = sign(tool, f"--kid={KID}", *basic, "--alg=")
  oa_in, oa_sig = sign(tool, f"--kid={KID}", *basic, "--alg=rsa-pss-sha512")
  r_in, r_sig = sign(tool, f"--kid={RFC_KEY_ID}", f"--seed={RFC_KEY_D}",
                     "--method=POST", "--authority=example.com",
                     "--path=/foo", "--components=@method,@path,@authority")
  rfc_request = [("Host", "example.com"),
                 ("Date", "Tue, 20 Apr 2021 02:07:55 GMT"),
                 ("Content-Type", "application/json"),
                 ("Content-Length", "18")]

  host = ("Host", "localhost")
  vectors = [
      vector("valid", [host, ("User-Agent", "TestBot/1.0"),
                       ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", "verified", verified),
      vector("unsigned-bot-user-agent", [host, ("User-Agent", "GPTBot")],
             "human", "no-signature"),
      vector("tampered", [host, ("User-Agent", "TestBot/1.0"),
                          ("Signature-Input", t_in), ("Signature", t_sig)],
             "unknown", "signature-verify-failed"),
      vector("scanner-shape",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", s_in),
              ("Signature", s_sig)], "verified-bot", "verified", verified),
      vector("other-tag", [host, ("User-Agent", "SomeOtherScheme/1.0"),
                           ("Signature-Input", o_in), ("Signature", o_sig)],
             "human", "no-web-bot-auth-signature", other=True),
      # RFC 9421 section 4.1: an intermediary's signature on the first
      # lines, the bot's on the second.
      vector("second-line",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", CDN_INPUT),
              ("Signature", CDN_SIG), ("Signature-Input", s_in),
              ("Signature", s_sig)], "verified-bot", "verified", verified),
      vector("bare-signature", [host, ("User-Agent", "LegacySigner/1.0"),
                                ("Signature", v_sig)],
             "unknown", "partial-signature-headers"),
      # "@path" binds the raw request target, not its decoded form.
      vector("escaped-path", [host, ("User-Agent", "TestBot/1.0"),
                              ("Signature-Input", e_in), ("Signature", e_sig)],
             "verified-bot", "verified", verified, wire_path="/wba%2Dprobe"),
      vector("same-line-dictionary",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT),
              ("Signature-Input", f"{CDN_INPUT}, {s_in}"),
              ("Signature", f"{CDN_SIG}, {s_sig}")],
             "verified-bot", "verified", verified),
      vector("unregistered-key",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", u_in),
              ("Signature", u_sig)], "signed-agent", "verified"),
      # "@path" is the path without its query.
      vector("query-dropped", [host, ("User-Agent", "TestBot/1.0"),
                               ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", "verified", verified, wire_path="/wba-probe?a=1"),
      # An empty first line does not hide the signature on the second.
      vector("empty-first-line",
             [host, ("Signature-Input", ""), ("Signature", ""),
              ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", "verified", verified),
      # Signed, but no authority to bind "@authority" to: fail closed.
      vector("no-authority", [("Signature-Input", v_in), ("Signature", v_sig)],
             "unknown", "no-authority", authority=""),
      vector("expired", [host, ("User-Agent", "TestBot/1.0"),
                         ("Signature-Input", x_in), ("Signature", x_sig)],
             "unknown", "stale-or-future-signature"),
      vector("key-not-found", [host, ("User-Agent", "TestBot/1.0"),
                               ("Signature-Input", n_in), ("Signature", n_sig)],
             "unknown", "key-not-found"),
      # RFC 9421 section 2.3 does not require alg. The key fixes the algorithm
      # (every key held is an Ed25519 key), so the signature verifies.
      vector("no-alg", [host, ("User-Agent", "TestBot/1.0"),
                        ("Signature-Input", na_in), ("Signature", na_sig)],
             "verified-bot", "verified", verified),
      # A genuine signature that states another algorithm than its key's.
      vector("other-alg", [host, ("User-Agent", "TestBot/1.0"),
                           ("Signature-Input", oa_in), ("Signature", oa_sig)],
             "unknown", "alg-not-ed25519"),
      # The B.2.6 request re-signed with the RFC's test key and the
      # web-bot-auth tag: a real Ed25519 verification with that key. Its key
      # has no registered name, so it is a signed agent.
      vector("rfc9421-test-key-tagged",
             rfc_request + [("Signature-Input", r_in), ("Signature", r_sig)],
             "signed-agent", "verified", method="POST",
             authority="example.com", wire_path="/foo?param=Value&Pet=dog"),
      vector("rfc9421-b26-ed25519",
             [("Host", "example.com"),
              ("Date", "Tue, 20 Apr 2021 02:07:55 GMT"),
              ("Content-Type", "application/json"), ("Content-Length", "18"),
              ("Signature-Input", RFC_B26_INPUT), ("Signature", RFC_B26_SIG)],
             "human", "no-web-bot-auth-signature", other=True, method="POST",
             authority="example.com", wire_path="/foo?param=Value&Pet=dog"),
  ]
  # "@authority" (RFC 9421 section 2.2.3): each port hands the service the
  # authority as received, and every port must reach the same value.
  def signed_for(authority):
    return sign(tool, f"--kid={KID}", "--method=GET",
                f"--authority={authority}", "--path=/wba-probe")

  def authority_vector(name, raw, signed, verdict, reason, source="host",
                       host_header=None):
    sig_in, sig = signed_for(signed)
    headers = []
    if source == "host":
      headers.append(("Host", raw))
    elif host_header is not None:
      headers.append(("Host", host_header))
    headers += [("User-Agent", "TestBot/1.0"), ("Signature-Input", sig_in),
                ("Signature", sig)]
    return vector(name, headers, verdict, reason,
                  verified if verdict == "verified-bot" else None,
                  authority=raw, authority_source=source)

  ok = ("verified-bot", "verified")
  mismatch = ("unknown", "signature-verify-failed")
  bad = ("unknown", "bad-authority")
  vectors += [
      authority_vector("authority-non-default-port", "example.com:8443",
                       "example.com:8443", *ok),
      # The port is part of "@authority": a signature without it fails.
      authority_vector("authority-port-left-out", "example.com:8443",
                       "example.com", *mismatch),
      authority_vector("authority-default-port-80", "example.com:80",
                       "example.com", *ok),
      # Dropped whatever the local scheme: behind a proxy that ends TLS the
      # server sees plain HTTP while the signer used https.
      authority_vector("authority-default-port-443", "example.com:443",
                       "example.com", *ok),
      authority_vector("authority-empty-port", "example.com:",
                       "example.com", *ok),
      authority_vector("authority-upper-case-host", "Example.COM:8443",
                       "example.com:8443", *ok),
      authority_vector("authority-trailing-dot", "example.com.",
                       "example.com.", *ok),
      authority_vector("authority-trailing-dot-left-out", "example.com.",
                       "example.com", *mismatch),
      authority_vector("authority-ipv6", "[2001:DB8::1]:8443",
                       "[2001:db8::1]:8443", *ok),
      authority_vector("authority-ipv6-default-port", "[2001:db8::1]:443",
                       "[2001:db8::1]", *ok),
      # HTTP/2 and HTTP/3: the authority arrives as ":authority".
      authority_vector("authority-h2", "example.com:8443", "example.com:8443",
                       *ok, source="h2-authority"),
      # HTTP/3 (and HTTP/2 on newer servers): ":authority" kept apart from
      # the header lines, with no Host line.
      authority_vector("authority-h3", "example.com:8443", "example.com:8443",
                       *ok, source="h3-authority"),
      # An absolute-form request target names the authority; Host is ignored
      # (RFC 9112 section 3.2.2).
      authority_vector("authority-absolute-form", "example.com:8443",
                       "example.com:8443", *ok, source="absolute-form",
                       host_header="other.example"),
      authority_vector("authority-user-info", "user@example.com",
                       "example.com", *bad),
      authority_vector("authority-port-out-of-range", "example.com:65536",
                       "example.com:65536", *bad),
  ]

  doc = {
      "comment": ("Web Bot Auth conformance vectors; every port's adapter "
                  "test must give these verdicts. Generated by "
                  "make_wba_conformance.py; do not edit by hand."),
      "now_unix_sec": NOW,
      "jwks": jwks(tool),
      "verified_bots": f"{KID}={BOT}",
      "vectors": vectors,
  }
  json.dump(doc, sys.stdout, indent=1)
  sys.stdout.write("\n")


if __name__ == "__main__":
  main()
