- **Some filters no longer keep anything of a page that may be private.**
  `outline_javascript`, `outline_css`, `hint_preload_subresources` and
  `insert_dns_prefetch`, which are off by default (in 2.10.0 and earlier, they
  did not have to be on in the configuration), could make a part of one
  visitor's page or the names of what it uses available to others. They now
  leave a page alone when it is an error page, sets a cookie, or has
  `Cache-Control: private` or `no-store`, or when the visitor logged in with
  HTTP authentication. The same goes for a page with `Vary: Cookie` or `Vary:
  Authorization` when the visitor sent that header, and for `Vary: *`. On a site
  that sends `Vary: Cookie`, visitors with any cookie, also one for statistics,
  no longer get these optimizations; the others do, and the filters learn from
  them. A personal page without any of these marks cannot be recognized, so mark
  such pages with `Cache-Control: private` before you use these filters. All
  caches start empty after this upgrade, also in memcached and Redis. Affected:
  2.13.0 and earlier. Update recommended.
