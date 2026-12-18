- Web Bot Auth: a key directory URL that is on
  `WebBotAuthKeyDirectoryAllowlist` is now fetched even without
  `WebBotAuthDirectoryHost` (before, nothing was fetched). To keep a URL
  configured but unfetched, remove it from the allowlist.
