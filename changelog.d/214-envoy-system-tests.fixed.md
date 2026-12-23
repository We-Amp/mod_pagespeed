- **Envoy: pages on an HTTPS listener are optimized.** Their stylesheets,
  scripts and images were fetched over plain HTTP from the HTTPS port, which
  failed, so the pages were served unchanged.
- **Envoy: no double work on the module's own fetches.** A resource the module
  fetched through its own listener was looked up and recorded a second time.
- **Envoy: the console uses the options of the virtual host and the request.**
  The cache lookup could report a miss for a resource that was in the cache.
- **Envoy: HEAD responses for pages carry the same `Vary` as GET.**
