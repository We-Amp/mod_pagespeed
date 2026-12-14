- **Envoy filter: HTML responses with trailers could be sent with an empty
  body.** An HTML response from the origin that ended with trailers reached
  the client without its body. It is now rewritten and sent in full, with
  its trailers after the body.
