- nginx: the module answers its own URLs (optimized resources with
  `.pagespeed.` in the name, `MapProxyDomain` paths and cache purge
  requests) only for the request as the client sent it, not after nginx
  sends the request elsewhere with an internal redirect (`error_page`,
  `try_files`, `index`, a named location). Pages reached that way are still
  optimized. In a location configured `pagespeed off` or
  `pagespeed EnableRewriting off`, a request's `PageSpeed=on` (query
  parameter, header or cookie) no longer turns the module on. A request's
  `PageSpeed=unplugged` acts as `off`.
