- **The HTML cache can answer a stored page for a while past its lifetime
  (`DaemonHtmlCacheGrace`, experimental).** With an optimizer library that
  publishes C API 1.18, `serve-cached-html` answers a page, or its Markdown
  copy, inside a grace window past its lifetime, never past
  `DaemonHtmlCacheMaxAge` and never past the origin's own
  `stale-while-revalidate`, while one request per page per 30 seconds in
  each server process goes to the origin to refresh it. Grace applies under
  `serve-cached-html` only; IIS, which answers Markdown copies only, also
  applies it under `serve-variants`. Pages whose origin says
  `must-revalidate`, `proxy-revalidate` or `no-cache`, and requests that send
  `max-age` or `min-fresh`, get no stale answer. The `Age` header is the
  page's true age, the other headers are those of a fresh answer, and no
  `stale-*` directive is added. Default: 3600 seconds under
  `DaemonHtmlCacheServeScope agents`, 0 under `all`. New counters
  `daemon_html_served_stale_grace_*`, `daemon_html_grace_refresh`,
  `daemon_html_grace_vetoed_*` and `daemon_html_removed_stale_*`; Apache sets
  the note `pagespeed-html-cache` and nginx the variable
  `$pagespeed_html_cache` for the access log.
