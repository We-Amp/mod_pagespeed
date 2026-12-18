- Web Bot Auth: `WebBotAuthKeyDirectoryUrl` now takes a list of key
  directories, comma-separated or by repeating the directive, up to 16, one
  per host; every URL must be on `WebBotAuthKeyDirectoryAllowlist`. Each
  directory is named by its URL's host, so a `WebBotAuthVerifiedBots` entry
  can name it as `keyid@host`, and keys without a `kid` match by their JWK
  thumbprint. When two directories publish one `kid` with different keys,
  the first listed is used. `WebBotAuthDirectoryHost` is no longer needed; it still renames
  a single directory, and with more than one URL the list is reported at
  startup and not fetched. A list that names a host twice, a non-https URL
  or more than 16 entries is a configuration error.
- Apache: fetched key directories now work as on nginx. Each child process
  refreshes them in the background into the metadata cache, children on one
  `FileCachePath` fetch each directory once per refresh, and requests only
  read the cached keys. The startup line about fetch settings that turn
  fetches off, and the `web_bot_auth_key_directory_fetch_disabled`
  statistic, now also apply on Apache.
