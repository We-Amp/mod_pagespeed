#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 We-Amp B.V.
"""Writes wba_conformance.json, the Web Bot Auth conformance vectors.

The signed vectors are minted by //pagespeed/kernel/webbotauth:
webbotauth_sign_tool at a fixed time, so the file is reproducible: the
keypair is deterministic and Ed25519 signatures are too. The cases follow
test/system/nginx/webbotauth_smoke.sh, plus the RFC 9421 Appendix B.2.6
Ed25519 example.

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

CDN_INPUT = 'cdn=("@method");created=1;keyid="cdn-key";alg="rsa-v1_5-sha256"'
CDN_SIG = "cdn=:QUJD:"


def run(tool, *args):
  return subprocess.run([tool, *args], check=True, capture_output=True,
                        text=True).stdout


def sign(tool, *args):
  out = run(tool, "--emit=headers", f"--created={CREATED}",
            f"--expires={EXPIRES}", *args)
  fields = dict(line.split("=", 1) for line in out.splitlines() if "=" in line)
  return fields["SIGINPUT"], fields["SIG"]


def jwks(tool):
  keys = []
  for kid in (KID, "unreg-kid"):
    doc = json.loads(run(tool, "--emit=jwks", f"--kid={kid}"))
    keys.extend(doc["keys"])
  return json.dumps({"keys": keys}, separators=(",", ":"))


def vector(name, headers, verdict, label=None, other=False, method="GET",
           authority="localhost", wire_path="/wba-probe"):
  return {
      "name": name,
      "method": method,
      "authority": authority,
      "wire_path": wire_path,
      "headers": [list(h) for h in headers],
      "verdict": verdict,
      "label": label or verdict,
      "other_signature": other,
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

  host = ("Host", "localhost")
  vectors = [
      vector("valid", [host, ("User-Agent", "TestBot/1.0"),
                       ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", verified),
      vector("unsigned-bot-user-agent", [host, ("User-Agent", "GPTBot")],
             "human"),
      vector("tampered", [host, ("User-Agent", "TestBot/1.0"),
                          ("Signature-Input", t_in), ("Signature", t_sig)],
             "unknown"),
      vector("scanner-shape",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", s_in),
              ("Signature", s_sig)], "verified-bot", verified),
      vector("other-tag", [host, ("User-Agent", "SomeOtherScheme/1.0"),
                           ("Signature-Input", o_in), ("Signature", o_sig)],
             "human", other=True),
      # RFC 9421 section 4.1: an intermediary's signature on the first
      # lines, the bot's on the second.
      vector("second-line",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", CDN_INPUT),
              ("Signature", CDN_SIG), ("Signature-Input", s_in),
              ("Signature", s_sig)], "verified-bot", verified),
      vector("bare-signature", [host, ("User-Agent", "LegacySigner/1.0"),
                                ("Signature", v_sig)], "unknown"),
      # "@path" binds the raw request target, not its decoded form.
      vector("escaped-path", [host, ("User-Agent", "TestBot/1.0"),
                              ("Signature-Input", e_in), ("Signature", e_sig)],
             "verified-bot", verified, wire_path="/wba%2Dprobe"),
      vector("same-line-dictionary",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT),
              ("Signature-Input", f"{CDN_INPUT}, {s_in}"),
              ("Signature", f"{CDN_SIG}, {s_sig}")], "verified-bot", verified),
      vector("unregistered-key",
             [host, ("User-Agent", "SignedAgentProbe/1.0"),
              ("Signature-Agent", SIG_AGENT), ("Signature-Input", u_in),
              ("Signature", u_sig)], "signed-agent"),
      # "@path" is the path without its query.
      vector("query-dropped", [host, ("User-Agent", "TestBot/1.0"),
                               ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", verified, wire_path="/wba-probe?a=1"),
      # An empty first line does not hide the signature on the second.
      vector("empty-first-line",
             [host, ("Signature-Input", ""), ("Signature", ""),
              ("Signature-Input", v_in), ("Signature", v_sig)],
             "verified-bot", verified),
      # Signed, but no authority to bind "@authority" to: fail closed.
      vector("no-authority", [("Signature-Input", v_in), ("Signature", v_sig)],
             "unknown", authority=""),
      vector("rfc9421-b26-ed25519",
             [("Host", "example.com"),
              ("Date", "Tue, 20 Apr 2021 02:07:55 GMT"),
              ("Content-Type", "application/json"), ("Content-Length", "18"),
              ("Signature-Input", RFC_B26_INPUT), ("Signature", RFC_B26_SIG)],
             "human", other=True, method="POST", authority="example.com",
             wire_path="/foo?param=Value&Pet=dog"),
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
