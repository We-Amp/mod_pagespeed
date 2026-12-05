- **A refused domain mapping no longer leaves part of itself behind.** A
  `MapProxyDomain` refused because the proxy path or the origin is already
  proxied no longer marks the origin as proxied, which made fetches through
  an earlier `MapOriginDomain` of that origin act as proxy fetches, and no
  longer leaves the new proxy path mapped to the origin for fetching. A domain
  that only a refused mapping added is no longer kept as a known domain.
  Source domains of the same directive that were accepted stay mapped, as
  before.
- **Wildcarded source domains of `MapRewriteDomain` and `MapOriginDomain`
  keep the whole path.** A URL matched by a source such as `*.example.com:*`,
  `http*://example.com` or `[*]` is now mapped to the target with its path
  intact; before, it could come out with a doubled slash
  (`http://localhost//a.css`).
