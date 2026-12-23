- **nginx: a reload no longer loses requests that are still open.** With the
  module loaded, `nginx -s reload` could close a connection without an answer,
  or cut a page off, when a request arrived or a page was still being sent at
  that moment. The old worker processes now finish those requests, as nginx does
  without the module. They wait at most 60 seconds for the module, or
  `worker_shutdown_timeout` plus 2 seconds if that is shorter. A page or file
  that an old worker process starts to answer after the reload began is sent as
  the original, not optimized.
