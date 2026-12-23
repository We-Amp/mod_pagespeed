- **Files that are stored compressed are no longer sent as if they were plain.**
  This is about stylesheets, scripts and SVG images that a site stores
  compressed and sends with their own `Content-Encoding`. They could reach
  visitors without that header, or with one that did not fit, so the file did
  not work:
  - Apache, nginx: a page that links to a brotli or zstd file got a rewritten
    address for it that was broken for every visitor, or with
    `inline_javascript` the compressed bytes in the page itself.
  - Apache: brotli and zstd files whose coding a header rule states
    (`Header set Content-Encoding br`) were broken at their own address too.
    Without the optimizer, so were `.css.gz` and `.js.gz` files
    (`AddEncoding gzip .gz`), for clients that do not accept gzip.
  - IIS (`customHeaders`): brotli and zstd stylesheets were damaged at their own
    address with the optimizer, gzip stylesheets and scripts without it. Pages
    that link to brotli or zstd files had the same fault as on Apache and nginx.
  The module now leaves brotli and zstd files alone, and the server itself
  answers any URL that ends in `.br`, `.gz` or `.zst`. Gzip files that a page
  links to are still optimized, at their rewritten address, and so are files
  that Apache compresses while sending them. Brotli and
  zstd files are recognized by their name or their contents.
  Two cases are left, both for a compressed file with a plain name such as
  `site.css`: a gzip file on IIS without the optimizer, and any brotli or zstd
  file in a directory that `LoadFromFile` maps. Give the file a name that shows
  the compression, such as `site.css.gz`, or keep a `Disallow` line for it.
  If you cannot update yet, add a `Disallow` line for each kind of file, with a
  `*` at the end so that a link with a query string matches too:
  `ModPagespeedDisallow *.css.br*` on Apache, `pagespeed Disallow *.css.br*;` on
  nginx, and `pagespeed Disallow *.css.br*` on IIS. A file whose name does not
  show the compression needs a line with its own path. Pages that a CDN or
  another cache still holds keep the broken address until they are refreshed,
  also after the update, so purge them there.
