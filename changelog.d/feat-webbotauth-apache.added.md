- Apache: `ModPagespeedWebBotAuth on` now checks Web Bot Auth signatures
  against a local key file (`ModPagespeedWebBotAuthKeyDirectoryFile`) or fetched
  key directories (`ModPagespeedWebBotAuthKeyDirectoryUrl`), counts them, serves the counter endpoint (`ModPagespeedWebBotAuthPublicCounter`)
  and sets the `X_VERIFIED_BOT` environment variable, the Apache counterpart
  of nginx's `$x_verified_bot`: the verdict (`human`, `signed-agent`,
  `unknown`) or `<name>, ed25519-verified`, for use in `LogFormat`
  (`%{X_VERIFIED_BOT}e`) and `mod_headers`. `ModPagespeedWebBotAuthBotDetection`
  works as on nginx. Off by default; nothing changes for servers that leave it
  off.
