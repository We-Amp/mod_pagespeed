- **nginx configurations with `gzip on;` and no `gzip_types`, `gzip_proxied`,
  `gzip_vary` or `gzip_http_version` now compress more.** In blocks with
  `pagespeed on`, stylesheets, scripts and SVG images are compressed too, with
  `Vary: Accept-Encoding` and a weak `ETag`. HTML, other types such as JSON,
  sites without the module and blocks with `gzip off;` do not change.
  - Clients behind a proxy (requests with a `Via` header) and HTTP/1.0 clients
    get these files compressed as well, which nginx does not do by default. A
    proxy in front that edits stylesheets or scripts, for example with
    `sub_filter`, must ask for them uncompressed:
    `proxy_set_header Accept-Encoding "";`.
  - That costs some CPU per response: in our test about 0.13 ms more for a 28 KB
    stylesheet, which was sent at a fifth of its size.
  - A compressed answer has no `Content-Length` and no byte ranges.
  - To keep the module's types out of a block, add `pagespeed gzip off;`. If you
    added `gzip_types` and the lines next to it as a workaround, they keep
    working and can stay.
- **nginx: `pagespeed gzip off;` now also works next to your own `gzip on;`.** It
  keeps the module from adding types there. Before, it had no effect in such a
  configuration.
