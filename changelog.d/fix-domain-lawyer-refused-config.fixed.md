- **A refused domain mapping no longer changes the domain configuration.** A
  `MapProxyDomain` refused because the proxy path or the origin is already
  proxied no longer marks the origin as proxied, which made fetches through
  an earlier `MapOriginDomain` of that origin act as proxy fetches, and no
  longer leaves the new proxy path mapped to the origin for fetching. A domain
  that a refused `MapRewriteDomain`, `MapOriginDomain`, `MapProxyDomain` or
  `ShardDomain` added is no longer kept as a known domain.
