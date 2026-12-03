- **The HTML cache is experimental and off by default.** Set
  `DaemonHtmlCache report-only` first to see what could be cached. With an
  optimizer library that publishes the HTML store policy (C API 1.12 or
  later), `report-only` counts each HTML response the policy would store or
  refuse and writes a decision log under `LogDir`; without one it does
  nothing. An explicit `report-only` without such a library is now silent:
  it no longer counts `daemon_html_unavailable` or warns that `LogDir` is not
  set. It never stores or serves a page, never changes a response or its
  headers, and sends nothing to the optimizer worker. The serving modes
  (`serve-variants`, `serve-cached-html`) need a library with C API 1.15 or
  later. What `report-only` costs once you turn it on, on Apache, nginx and
  IIS with a 1.12 or later library (on Envoy it never reports):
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
    says the decision log is off. Setting the mode back to `off` stops new
    lines but leaves the existing day files in place. The daily cap is
    shared by every server process and virtual host that writes to that
    `LogDir`: a burst of traffic can reach it early, and the day's later
    decisions are then dropped (disk use stays bounded; the drops, like those
    over the per-second limit, count in `daemon_html_log_dropped`). Each line
    records the request's host and path (cut at the query string, fragment or
    `;` parameters, which are never written), so treat the log like an access
    log.
