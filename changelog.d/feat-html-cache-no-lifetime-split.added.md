- **The HTML cache tells pages with no caching header from `no-cache` pages, and
  can store the first kind for AI agents.** `daemon_html_refused_no_lifetime` is
  now also counted in two parts: `daemon_html_refused_no_lifetime_absent`
  (neither the origin nor the server configuration sent a caching header:
  `Cache-Control` or a targeted one such as `CDN-Cache-Control`,
  `Edge-Control`, `Expires`, `Pragma`, `Surrogate-Control` or
  `X-Accel-Expires`, on nginx even one `proxy_hide_header` hides) and
  `daemon_html_refused_no_lifetime_no_cache` (one was sent, such as `no-cache`
  or `max-age=0`). The module's own `no-cache` on rewritten HTML counts as no
  header. The new `DaemonHtmlCacheAgentDefaultMaxAge` (seconds, default 0, off;
  server or virtual host level only) stores a page of the first kind, requested
  anonymously, with that lifetime under the `DaemonHtmlCacheMaxAge` cap, and
  serves it, and its Markdown copy, only under `DaemonHtmlCacheServeScope
  agents`. Turn it on only if every page without caching headers is the same
  for every anonymous visitor (no variation by IP address, country, language or
  server-side test without a `Vary` or a cookie). It never applies to a page
  with `no-cache`, `private`, `no-store` or `Set-Cookie`, adds no header to any
  response, and has no effect in `report-only`, under scope `all` or with an
  optimizer library older than C API 1.15 (the module logs why, once per
  server or virtual host and worker process). Changing
  it, or a `DaemonHtmlCacheMaxAge` that caps it, leaves the entries it stored
  unserved until the pages are stored again.
  `daemon_html_would_store_agent_default` counts the pages judged storable only
  through it, not the entries written.
