- **The HTML cache is marked experimental, and `DaemonHtmlCache report-only`
  does nothing without a library that can report.** The directive's help, the
  guide in `docs/html-cache-serve-variants.md` and the admin console's HTML
  cache panel say the HTML cache is experimental: its behaviour, counters and
  decision log may change between releases. `DaemonHtmlCache` stays `off` by
  default on Apache, nginx, IIS and Envoy. `report-only` reports only with an
  optimizer library that publishes the HTML store policy (C API 1.12 or
  later); without one it now does nothing at all: no per-request work, no
  counters and no warning (before, it counted each HTML response in
  `daemon_html_unavailable`). On Envoy, which has no HTML cache,
  `report-only` does nothing, and only `serve-variants` and
  `serve-cached-html` count `daemon_html_unavailable`. The serving modes are
  unchanged. The admin console's panel, when the HTML cache is off, suggests
  `DaemonHtmlCache report-only` as the first step.
