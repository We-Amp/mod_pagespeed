- Apache: a request the server answers with a local error page
  (`ErrorDocument`) is left to Apache: the visitor gets the error page, not
  an optimized resource, in-place optimized content or proxied content. A
  request that a rewrite or an internal redirect sends to another file or
  server is served as Apache serves it, without in-place optimization.
