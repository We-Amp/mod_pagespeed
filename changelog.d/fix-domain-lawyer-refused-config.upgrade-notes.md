- **`MapProxyDomain` with a rewrite domain is applied all or nothing.** When
  any part of `MapProxyDomain proxy origin rewrite_domain` is refused, for
  example because the origin is not a valid domain, nothing of it is applied.
  Before, the proxy domain could still be rewritten to, and authorize, the
  rewrite domain. Check the server log for "Cannot map" and "conflicting"
  messages after upgrading.
- **Unusable domain entries are refused.** `Domain http://` (a scheme with no
  host) is refused with a warning instead of being accepted as an entry that
  matches nothing. A wildcarded source domain of `MapRewriteDomain` or
  `MapOriginDomain` that does not form a valid URL, such as `[*]` or one with
  a wildcarded port (`*.example.com:*`), is refused with a "Cannot map"
  warning; such a source could not be mapped correctly. A `Domain` entry with
  a wildcarded port still works.
