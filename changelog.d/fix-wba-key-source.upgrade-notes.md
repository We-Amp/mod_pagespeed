- **Web Bot Auth with a local key file and a fetched directory: review
  `WebBotAuthVerifiedBots`.** With both `WebBotAuthKeyDirectoryFile` and
  `WebBotAuthKeyDirectoryUrl` configured, an entry that is a plain `kid`
  no longer applies its name: requests signed with that key classify as
  `signed-agent`, and the server log names each such entry when the
  configuration is loaded ("names no key source"). Write the entry with the
  key's RFC 7638 JWK thumbprint as the key id, or name the key source:
  `keyid@file=name` for the local key file, `keyid@host=name` with the
  `WebBotAuthDirectoryHost` value for the fetched directory. Configurations
  with one key source need no change. A key that the local file and the
  fetched directory both hold under the same key id counts for either
  source. An entry now read as `keyid@source` is logged when the
  configuration is loaded; if that whole text was meant as the key id, write
  `keyid@source@source=name`. In the exact counter document a
  signer matched by a source-qualified entry is listed under
  `keyid@source`.
- **Key lookup order with a local key file and a fetched directory.** A key
  id that names a key in the local file, by `kid` or by thumbprint, is
  verified with that key. The fetched directory is consulted next. A local
  file that holds a single key without a `kid` answers only key ids the
  fetched directory does not have. The same order applies to RSL-CAP issuer
  keys.
- **`RslCapIssuer` with a local key file and a fetched directory names its
  source.** With both `RslCapKeyDirectoryFile` and `RslCapKeyDirectoryUrl`
  configured, write the pin as `issuer@file` or `issuer@host` (the
  `RslCapDirectoryHost` value). A pin that names no source then accepts no
  token (401), and the server log says so when the configuration is loaded.
  With one issuer key source the pin works as before.
- **Directory keys whose `kid` contains a control character are not
  loaded.** Such a key is skipped; the other keys of the document load as
  before.
- **A `WebBotAuthVerifiedBots` entry with an empty name is skipped.**
  `keyid=` is reported as "not keyid=name" when the configuration is loaded
  and no longer marks that key id as a verified bot.
