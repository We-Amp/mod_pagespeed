- **`MapProxyDomain` with a rewrite domain is applied all or nothing.** When
  any part of `MapProxyDomain proxy origin rewrite_domain` is refused, for
  example because the origin is not a valid domain, nothing of it is applied.
  Before, the proxy domain could still be rewritten to, and authorize, the
  rewrite domain. Check the server log for "Cannot map" and "conflicting"
  messages after upgrading.
- **A second proxy path for the same origin no longer fetches from it.**
  Within one configuration scope (server-wide, one virtual host or server
  block, or one `.htaccess`), `MapProxyDomain` refuses a mapping whose
  origin already has a proxy path, or already has a rewrite domain from
  `MapRewriteDomain`, and logs "conflicting proxies". Before, the refused
  proxy path still fetched from that origin. Now it is not mapped at all, so
  requests to it are no longer proxied. A proxy path in a virtual host for
  an origin whose proxy path is configured server-wide is not affected. To
  serve one origin under two paths, keep one `MapProxyDomain` and send the
  second path to the first with the web server's own rewrite or alias, or
  give each proxy path its own origin path where you control the origin.
- **A domain entry with no host is refused.** `Domain http://` or
  `Domain http://:8080` (a scheme, and perhaps a port, with no host) is
  refused with a warning instead of being accepted as an entry that matches
  nothing.
