- **`DaemonHtmlCache serve-cached-html` (experimental) is a mode of its
  own.** With an optimizer library that publishes C API 1.15 the mode serves
  the Markdown copies of stored pages exactly as `serve-variants` does and, on
  Apache and nginx, also answers HTML requests from the stored page (see their
  entries). On IIS it serves the Markdown copies only: an HTML request goes to
  the origin, as with `serve-variants`. `DaemonHtmlCacheCredentialed` takes
  effect with a 1.15 library, in `serve-variants` and in `serve-cached-html`.
  `DaemonHtmlCacheServeScope` and `DaemonHtmlCacheMaxAge` are passed to the
  library and apply to the stored-page answer on Apache and nginx; on IIS they
  change nothing. `DaemonHtmlCacheIgnoreCookies`
  and `DaemonHtmlCacheIgnoreCookie` take effect with a 1.15 library too (see
  the cookie and credential policy entry). The same lines load as before, and
  a line that failed to load still fails.
