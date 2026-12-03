- **Apache: `DaemonHtmlCache serve-cached-html` (experimental) answers HTML requests from the
  stored page, through the rewriter.** With `ModPagespeedDaemonHtmlCache
  serve-cached-html` and a C API 1.15 optimizer library, Apache now answers an
  HTML request the HTML cache allows (by default a known AI agent's) from the
  stored origin page instead of the origin. What an operator can rely on:
  - The answer runs after httpd's access, authentication and authorization
    checks, so access control added after a page was stored still applies.
    It also runs ahead of `mod_proxy`, so a proxied origin is served from the
    cache too. A request with a TLS client certificate (read from `mod_ssl`) is
    treated like an authenticated one: it is never stored or answered from the cache.
  - The stored page enters the response where the origin's page met the
    module's HTML rewriter: the page is rewritten again, and `mod_expires`,
    `mod_headers` (`Header add`), `mod_deflate` and any other stage after the
    rewriter run as they do for the origin's answer, so the response carries
    the same headers and the same compression. Stages configured ahead of the
    rewriter (for example SSI with `INCLUDES`, `Substitute` or
    `mod_proxy_html`) are not run again on their own output. A stored page is
    answered with `Age` and the origin's `Cache-Control` and `Expires` lines,
    and never with a stored `Set-Cookie`, `ETag` or `Last-Modified`.
  - The rewriter must be in the request's filter chain under its own name
    (added with `AddOutputFilterByType MOD_PAGESPEED_OUTPUT_FILTER ...` or
    `SetOutputFilter`). When it is not, for example when it sits inside a
    filter chain you declared yourself, the request goes to the origin as
    before (`daemon_html_fallthrough_no_rewriter_filter`).
  - A page answered from the cache is never recorded or stored again, so
    its lifetime ends on time. A page whose origin sends
    `Cache-Control: no-transform` is never stored on Apache, because that
    line turns the rewriter off for the page.
  - A `POST`, `PUT`, `DELETE` or other unsafe request answered with a success
    or redirect status invalidates the stored page of its URL and of up to
    two same-host `Location` and `Content-Location` targets, including
    redirects answered by `mod_alias`, `mod_rewrite` and CGI scripts. It takes
    effect at once in the server process that answered the request, and in
    the other server processes within the cache's maximum age
    (`DaemonHtmlCacheMaxAge`, or the page's own lifetime when shorter). This
    invalidation also applies with `serve-variants` on Apache, where it
    removes the page's Markdown copy with it.
