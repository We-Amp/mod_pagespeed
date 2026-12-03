- **`DaemonHtmlCache report-only` is now on by default.** A server that never
  set `DaemonHtmlCache` and has an optimizer library that publishes the HTML
  store policy (C API 1.12 or later) now reports on its HTML pages. It counts
  and logs decisions only: it never stores or serves a page, never changes a
  response or its headers, and sends nothing to the optimizer worker. What it
  costs, for each HTML response the module rewrites: a copy of up to the first
  64 KiB of the body, a scan of the body for the values of listed analytics
  cookies the request carries, the library's classification of the response
  and a classification of the request's `User-Agent`. Where `LogDir` is set it
  writes a decision log to `<LogDir>/daemon-html/decisions-YYYY-MM-DD.jsonl`,
  at most 100 lines per second per server process and about 50 MB per day,
  and keeps 14 days of files; without `LogDir` it logs a warning that the
  decision log is off. A server without such a library, and Envoy, pays
  nothing. To turn it off: `ModPagespeedDaemonHtmlCache off` (Apache),
  `pagespeed DaemonHtmlCache off;` (nginx) or `pagespeed DaemonHtmlCache off`
  (IIS).
