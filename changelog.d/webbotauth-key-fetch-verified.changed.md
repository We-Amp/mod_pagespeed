- Key-directory fetches always verify the server certificate and host name,
  whatever the server's other fetch settings say. If a server's fetch settings
  would weaken this, key-directory fetches are turned off for that server and
  one line is logged at startup; a local key file still works.
- Key-directory fetches connect directly to the key directory's host. They no
  longer use `FetchProxy` or a proxy from the environment (`https_proxy`,
  `all_proxy`), and there is no setting to send them through one. If your
  server can reach the internet only through a proxy, these fetches now fail:
  allow direct HTTPS connections to the key directory's host, or download the
  keys yourself and set `WebBotAuthKeyDirectoryFile` (on nginx also
  `RslCapKeyDirectoryFile`). Remove the key-directory URL when you do, and
  change any `@<directory host>` in `WebBotAuthVerifiedBots` or `RslCapIssuer`
  to `@file`. You then have to update that file when the keys change. With
  neither, signatures that need a fetched key are not verified, and with
  `RslCapEnforcement` on, requests whose token needs such a key get a 401.
