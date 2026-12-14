- **Envoy filter: responses that end with trailers are now optimized in
  place, and responses to HEAD requests are no longer rewritten.** A
  cacheable resource whose response ended with trailers was never stored
  for in-place optimization. An HTML response to a HEAD request is now
  passed through unchanged.
