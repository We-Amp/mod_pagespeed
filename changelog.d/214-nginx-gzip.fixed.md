- **nginx: stylesheets, scripts and SVG images are compressed on a stock Debian
  or Ubuntu configuration.** Their `nginx.conf` has `gzip on;` without
  `gzip_types`, and that line used to cancel the module's whole compression
  setup, so with the optimizer worker the optimized files, files with a query
  such as `style.css?ver=6.4` and `.pagespeed.ce.` files were sent uncompressed.
  A `gzip on;` with no other gzip setting now covers stylesheets, scripts and
  SVG images in blocks with `pagespeed on`.
- **nginx: `Vary: Accept-Encoding` is no longer sent twice** when the module set
  up compression and the origin already sends that header.
- **nginx: your own `gzip_proxied` now also works below `pagespeed on;`.** Placed
  after that line, in the same block or in a block around it, and with no `gzip`
  directive before it, the directive had no effect: requests with a `Via` header,
  which many CDNs and proxies add, were answered uncompressed. Your `gzip` lines
  can now go above or below `pagespeed on;`.
