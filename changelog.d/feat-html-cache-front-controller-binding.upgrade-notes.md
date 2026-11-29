- **On Apache and IIS the HTML cache stores and serves only with optimizer
  C API 1.15.** These servers bind every stored page to its target, which
  needs the 1.15 library. With an older library a vhost in `serve-variants`
  or `serve-cached-html` runs report-only: nothing is stored or served,
  Markdown copies included, one warning is logged, and requests and responses
  are counted in `daemon_html_serve_unavailable` (`serve-variants`) or
  `daemon_html_serve_cached_html_unavailable` (`serve-cached-html`). nginx is
  unchanged. On Apache, a deploy that changes the document root or the
  handler stores every page once more, and servers that share a cache
  volume with different document roots or handlers replace each other's
  pages. Upgrade the optimizer first, then the module.
