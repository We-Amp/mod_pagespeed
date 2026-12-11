- **Web Bot Auth with both a local key file and a fetched directory: qualify
  `WebBotAuthVerifiedBots` entries.** Write each entry as `keyid@file=name`
  or `keyid@<WebBotAuthDirectoryHost>=name`, or use the key's JWK
  thumbprint as the key id. Any other entry is labelled `signed-agent`, not
  a verified bot, and a warning is logged when the configuration is loaded.
- **RSL-CAP with both `RslCapKeyDirectoryFile` and `RslCapKeyDirectoryUrl`:
  qualify `RslCapIssuer`.** Write it as `issuer@file` or
  `issuer@<RslCapDirectoryHost>`. An unqualified pin accepts no token
  (`401`), and a warning is logged when the configuration is loaded.
- **Key directories:** keys whose `kid` contains a control character are
  skipped.
