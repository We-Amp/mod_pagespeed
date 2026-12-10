- **Web Bot Auth keys without a `kid` verify.** The Web Bot Auth verifier
  now finds a directory key by its RFC 7638 JWK thumbprint as well as by its
  `kid`, for keys read from `WebBotAuthKeyDirectoryFile` and keys fetched from
  `WebBotAuthKeyDirectoryUrl`. Requests signed with a key that a directory
  publishes without a `kid` now verify instead of classifying as `unknown`.
  The thumbprint is computed from the decoded key bytes, a thumbprint takes
  precedence over a `kid`, and a `keyid` in thumbprint form only ever matches
  the key it is the thumbprint of; a `keyid` that matches no thumbprint and no
  `kid` still classifies as `unknown`. `WebBotAuthVerifiedBots` accepts
  thumbprints as key ids.
