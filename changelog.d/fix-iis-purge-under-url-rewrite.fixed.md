- **IIS: a cache purge for a URL that a URL Rewrite inbound rule rewrites now
  works.** A `PURGE` (the configured `PurgeMethod`) from a local client for
  such a URL was refused and answered by the site, often with `200`, while the
  stored copy kept being served. The module now judges whether a request is
  local on the headers the client sent, so the `X-Original-URL` header that
  URL Rewrite adds no longer counts as a sign of a reverse proxy. Requests a
  reverse proxy on the same server relays with a forwarding header are still
  refused.
