- **IIS behind a TLS-terminating proxy: set `RespectXForwardedProto on`.**
  IIS used to apply `X-Forwarded-Proto` whatever `RespectXForwardedProto`
  said. A site behind a proxy that terminates TLS and sends
  `X-Forwarded-Proto: https` now needs `pagespeed RespectXForwardedProto on`
  in its `pagespeed.config` (or the machine-wide one) for the module to keep
  treating its pages as https. Without it, the module uses the scheme of the
  connection from the proxy. If the proxy reaches IIS on a port other than the
  default for that connection (80 for http, 443 for https), that port now
  stays in the URL the module works with. Either bind the site to the default
  port for that connection behind the proxy, or map the public address onto
  the back-end one and fetch the back-end address from the server itself,
  for example for a site on port 8080:
  `pagespeed MapRewriteDomain https://www.example.com https://www.example.com:8080`
  and
  `pagespeed MapOriginDomain http://localhost:8080 https://www.example.com:8080`.
  Rewritten resource URLs then name the public address.
