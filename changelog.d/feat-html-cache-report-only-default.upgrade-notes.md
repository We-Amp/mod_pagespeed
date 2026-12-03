- **`DaemonHtmlCache report-only` is now on by default (HTML cache,
  experimental).** A server that never set `DaemonHtmlCache` and has an
  optimizer library that publishes the HTML store policy (C API 1.12 or later)
  now reports on its HTML pages. It counts and logs decisions only: it never
  stores or serves a page, never changes a response or its headers, and sends
  nothing to the optimizer worker. What it costs on Apache, nginx and IIS with
  such a library:
  - For every request the module handles, images and stylesheets included:
    the request's `User-Agent` is classified against the built-in list of AI
    agent tokens and counted in `daemon_html_agent_class_*`; on nginx the main
    request's URL is parsed and its host checked; on Apache the
    handler, file, path info and query of the request are noted; on IIS
    the URL the request executes is read.
  - For each HTML response the module rewrites (a `200` with a body, not a
    `HEAD`): the request's facts and the response's header lines are copied
    (as the origin sent them and as the server sends them; on Apache also a
    baseline, and a small per-response object is allocated), up to the first
    64 KiB of the body is copied, and the library classifies the response.
    With C API 1.15 or later the request policy (credentials, request headers,
    path) is also evaluated and the body is scanned for the values of listed
    analytics cookies the request carries.
  - Where `LogDir` is set, a decision log is written to
    `<LogDir>/daemon-html/decisions-YYYY-MM-DD.jsonl`, at most 100 lines per
    second per server process and about 50 MB per day, and 14 days of files
    are kept (at most about 700 MB per `LogDir`); without `LogDir` a warning
    says the decision log is off. Turning the mode off stops new lines but
    leaves the existing day files in place.
  A server without such a library, and Envoy, pays nothing. To turn it off:
  `ModPagespeedDaemonHtmlCache off` (Apache), `pagespeed DaemonHtmlCache off;`
  (nginx) or `pagespeed DaemonHtmlCache off` (IIS).
