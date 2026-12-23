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
- Apache: key directories are fetched as on nginx: in the background, once per
  refresh for all child processes on one `FileCachePath`. Requests only use the
  keys that were fetched before.
- nginx and Apache: the new statistic `web_bot_auth_key_directory_fetch_disabled`
  is 1 while key-directory fetches are off for a server because its `FetchHttps`
  setting relaxes the certificate checks.
