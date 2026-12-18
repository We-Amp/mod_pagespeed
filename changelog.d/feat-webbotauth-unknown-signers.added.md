- Web Bot Auth: requests signed with a key that none of your key sources
  holds are now counted, in the `web_bot_auth_unknown_signer` statistic (with
  `WebBotAuthTelemetry` on) and in the counter document, whose exact form also
  lists up to 32 hosts their `Signature-Agent` claims under
  `unknown_signer_claimed_hosts`. These hosts are the requester's claim, not
  verified. The counter document starts counting afresh after the upgrade.
- Web Bot Auth: the new `WebBotAuthAcceptUnknownSigners` option (default off)
  serves such requests as a known agent, like a request whose User-Agent
  names one, and labels them `unverified` in `$x_verified_bot` /
  `X_VERIFIED_BOT`. No key is fetched for them. Anyone can add signature
  headers, so they get nothing that needs a verified signature: no
  `WebBotAuthVerifiedBots` name, no `WebBotAuthBotDetection` and no verified
  count. A signature that fails against a key you hold, or that is malformed
  or expired, stays `unknown`.
