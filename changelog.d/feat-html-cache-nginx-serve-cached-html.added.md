- **nginx: `DaemonHtmlCache serve-cached-html` (experimental) answers HTML requests from the
  stored page, through the rewriter.** On nginx 1.13.10 and later, with a C API
  1.15 optimizer library, an HTML request the HTML cache allows (by default a
  known AI agent's, see `DaemonHtmlCacheServeScope`) is answered from the
  stored origin page instead of the origin. What an operator can rely on:
  - The answer runs after nginx's access phases (`allow`/`deny`,
    `auth_basic`, `auth_request`), so access control added after a page was
    stored still applies. A request with a TLS client certificate is treated
    like an authenticated one: it is never stored or answered from the cache.
  - The stored page enters the response where the origin's page met the
    module's HTML rewriter: the page is rewritten again, and `add_header`,
    `expires`, `gzip` and every other stage after the rewriter run as they do
    for the origin's answer, so the response carries the same caching headers
    and the same compression as a miss. Body filters nginx runs ahead of the
    module (`sub_filter`, SSI) are not run again on their own output. A page
    whose output includes a subrequest's (SSI `include`, `add_before_body`,
    `add_after_body`) is never stored, since the included part's own caching
    rules would not be respected (`daemon_html_refused_subrequest_output`).
    Output that a scripting module composes before the response header is
    sent cannot be told apart from the page's own and is the operator's
    responsibility. A stored page is never answered with a stored
    `Set-Cookie`, `ETag` or `Last-Modified`.
  - A page answered from the cache is never recorded or stored again, so its
    lifetime ends on time. A page whose origin sends
    `Cache-Control: no-transform` is never stored, because that line turns
    the rewriter off for the page. A page nginx answered from its own cache
    (`proxy_cache`, `fastcgi_cache`) as a stale, updating or revalidated copy
    is never stored (`daemon_html_refused_upstream_cache`).
  - The cache reads for a serve, Markdown copies included, no longer run on
    nginx's event thread: they run on a queue of their own. A request whose
    read cannot be queued (64 pending in one worker) goes to the origin
    (`daemon_html_fallthrough_serve_queue_full`); a client that goes away
    while its read is pending is let go once the read finished.
  - A `POST`, `PUT`, `DELETE` or other unsafe request answered with a success
    or redirect status invalidates the stored page of its URL and of up to
    two same-host `Location` and `Content-Location` targets. It takes effect
    at once in the worker that answered the request, and in the other
    workers within the cache's maximum age (`DaemonHtmlCacheMaxAge`, or the
    page's own lifetime when shorter). This invalidation also applies with
    `serve-variants` on nginx, where it removes the page's Markdown copy with
    it.
  - In `serve-cached-html` a request the cache's request checks refuse (an
    AJAX marker, a header the cache key does not contain, a credential) is
    evaluated at the serve and again when its answer is recorded, and the
    `daemon_html_refused_*` counters count each evaluation.
  - Before nginx 1.13.10 nothing is served from the cache, and each worker
    logs one warning.
