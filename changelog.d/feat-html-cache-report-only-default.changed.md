- **The HTML cache is marked experimental, and `DaemonHtmlCache` now defaults
  to `report-only` instead of `off`** on Apache, nginx, IIS and Envoy. The
  directive's help, the guide in `docs/html-cache-serve-variants.md` and the
  admin console's HTML cache panel say it is experimental: its behaviour,
  counters and decision log may change between releases. `report-only` only
  reports, and only with an optimizer library that publishes the HTML store
  policy (C API 1.12 or later). Without such a library it does nothing at all:
  no per-request work, no counters and no warning, also where `report-only` is
  set explicitly (before, it counted each HTML response in
  `daemon_html_unavailable`). On Envoy, which has no HTML cache, `report-only`
  does nothing, and only `serve-variants` and `serve-cached-html` count
  `daemon_html_unavailable`. The serving modes are unchanged. The admin
  console reads an unlisted `DaemonHtmlCache` as `report-only`.
