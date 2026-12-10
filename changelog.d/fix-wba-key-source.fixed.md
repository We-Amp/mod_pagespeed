- **Web Bot Auth: a verified-bot name is bound to the key or the source that
  verified.** When more than one key source is configured, a verified-bot
  name is applied only to the key it names, or to the source it names. With
  both `WebBotAuthKeyDirectoryFile` and `WebBotAuthKeyDirectoryUrl` set, a
  `WebBotAuthVerifiedBots` entry names a key by its JWK thumbprint, or a
  source as `keyid@file=name` or `keyid@<WebBotAuthDirectoryHost>=name`;
  other verified requests classify as `signed-agent`. The per-signer
  counters attribute a name by the same rule, and the RSL-CAP issuer pin
  follows the same source binding. Update recommended for sites that act on
  the verified-bot label, or that enforce RSL-CAP, with both a local key
  file and a fetched directory configured. Configurations with one key
  source behave as before, apart from the key file parsing changes in the
  upgrade notes.
