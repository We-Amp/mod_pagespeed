- **`MapProxyDomain` with a rewrite domain is applied all or nothing.** When
  any part of `MapProxyDomain proxy origin rewrite_domain` is refused, for
  example because the origin is not a valid domain, nothing of it is applied.
  Before, the proxy domain could still be rewritten to, and authorize, the
  rewrite domain. Check the server log for "Cannot map" and "conflicting"
  messages after upgrading.
- **A domain entry with no host is refused.** `Domain http://` or
  `Domain http://:8080` (a scheme, and perhaps a port, with no host) is
  refused with a warning instead of being accepted as an entry that matches
  nothing.
