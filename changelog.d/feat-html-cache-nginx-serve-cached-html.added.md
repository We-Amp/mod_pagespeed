- **nginx: `DaemonHtmlCache serve-cached-html` answers HTML requests from the
  stored page, through the rewriter.** On nginx 1.13.4 and later, a request the
  optimizer library admits (by default a known AI agent, see
  `DaemonHtmlCacheServeScope`) is answered from the stored origin page after
  nginx's access phases have run. The page enters the module's own HTML
  rewriter exactly where a miss's body does, so `add_header`, `expires`,
  `gzip`, `ssi` and `sub_filter` act on a hit as they do on a miss and run
  once; the hit carries `Age` and the origin's stored `Cache-Control` and
  `Expires` lines, never `ETag`, `Last-Modified` or `Set-Cookie`, and nothing
  is recorded or stored again from it. The cache reads for a serve (Markdown
  copies included) no longer run on nginx's event thread: they run on a queue
  of their own, and a request whose read cannot be queued (64 pending in one
  worker) goes to the origin, counted as `daemon_html_read_queue_full`; a
  client that goes away while its read is pending is let go once the read
  finished. A `POST`, `PUT`, `DELETE` or other unsafe request answered with a
  success or redirect status invalidates the page it names, and up to two
  same-host `Location` and `Content-Location` targets, in that worker at once
  and in the cache shortly after. A request that presents a TLS client
  certificate counts as credentialed: it is neither stored nor answered from
  the cache. Before nginx 1.13.4 nothing is served from the cache and one
  warning is logged.
