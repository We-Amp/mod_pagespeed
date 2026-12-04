- **`DaemonHtmlCache serve-variants` (experimental) stores HTML pages and
  serves their Markdown copies on Apache and nginx.** In this mode the server keeps a copy
  of each HTML page that its headers allow a shared cache to keep, and answers
  a request that prefers `text/markdown` with the Markdown copy that the
  optimizer worker derives from it; every other request gets the HTML page,
  unchanged. It needs `AgentOptimize on`, an optimizer library that publishes
  C API 1.15 and a worker started with `--html-mode markdown-static` (or
  `markdown-rendered`) and `--agent-optimize`. After upgrading, stop the web
  server and the pagespeed-optimizer service, then start the optimizer and
  then the web server. A graceful reload is not enough. Start with
  `report-only` and read its counters and decision log first. Without those
  conditions the mode runs as `report-only` and logs why when the state
  changes. IIS serves Markdown copies too (see its
  own entry). On Envoy, which has no HTML cache, each HTML response is counted
  as `daemon_html_unavailable`. The Apache and nginx entries in this section
  list what each server stores and serves, and the guide in
  `docs/html-cache-serve-variants.md` covers the steps and the limits.
  `serve-cached-html` is a mode of its own (see its entries).
- **The HTML cache decision log names what the server configuration added.**
  With an optimizer library that publishes C API 1.14, a report-only line on
  Apache carries `vhost_added`: the names (never the values) of the response
  headers that the server's own configuration, such as `mod_headers` or
  `mod_expires`, added or changed after the module recorded the response.
  nginx reads a single header view, so its lines carry no `vhost_added`.
