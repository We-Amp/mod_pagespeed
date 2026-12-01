- **Wildcard domain entries match on scheme, host and port only.** An entry
  with `*` or `?` in `Domain`, `MapRewriteDomain` or `MapOriginDomain`, such
  as `*.example.com`, `example.*` or `www.example.com*`, now matches a URL
  by its scheme, host and port alone. Before, text in the userinfo part of
  a URL (`user:password@` in front of the host) took part in the match, so
  such an entry could match a URL on another host. A `?` in the source
  domain of a mapping is now always a wildcard character, so
  `MapRewriteDomain http://a a?b.com` maps hosts such as `axb.com` to `a`.
