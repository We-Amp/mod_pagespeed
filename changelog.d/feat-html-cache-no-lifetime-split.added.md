- **The HTML cache tells pages with no caching header from `no-cache` pages, and
  can store the first kind for AI agents.** `daemon_html_refused_no_lifetime` is
  now also counted in two parts: `daemon_html_refused_no_lifetime_absent`
  (neither the origin nor the server configuration sent a caching header) and
  `daemon_html_refused_no_lifetime_no_cache` (one was sent, such as `no-cache`
  or `max-age=0`). The module's own `no-cache` on rewritten HTML counts as no
  header. The new `DaemonHtmlCacheAgentDefaultMaxAge` (seconds, default 0, off;
  server or virtual host level only) stores a page of the first kind, requested
  anonymously, with that lifetime under the `DaemonHtmlCacheMaxAge` cap, and
  serves it only under `DaemonHtmlCacheServeScope agents`. It never applies to a
  page with `no-cache`, `private`, `no-store` or `Set-Cookie`, adds no header to
  any response, and has no effect in `report-only`, under scope `all` or with an
  optimizer library older than C API 1.15 (the module logs once why).
  `daemon_html_would_store_agent_default` counts such stores.
