- **Serving from the HTML cache (experimental) needs optimizer library C API 1.15 or later,
  on every server.** With an older library a vhost in `DaemonHtmlCache
  serve-variants` or `serve-cached-html` runs report-only on Apache, nginx
  and IIS alike: nothing is stored or served from the HTML cache, Markdown
  copies included, one warning names the library's version, and requests
  and responses are counted in `daemon_html_serve_unavailable`
  (`serve-variants`) or `daemon_html_serve_cached_html_unavailable`
  (`serve-cached-html`). Upgrade the optimizer first, then the module.
