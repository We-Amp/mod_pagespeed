- **IIS behind a TLS-terminating proxy: set `RespectXForwardedProto on`.**
  IIS used to apply `X-Forwarded-Proto` whatever `RespectXForwardedProto`
  said. A site behind a proxy that terminates TLS and sends
  `X-Forwarded-Proto: https` now needs `pagespeed RespectXForwardedProto on`
  in its `pagespeed.config` (or the machine-wide one) for the module to keep
  treating its pages as https. Without it, the module uses the scheme of the
  connection from the proxy. If the proxy reaches IIS on a port other than the
  default for that connection (80 for http, 443 for https), that port now
  stays in the URL the module works with, as it does on Apache and nginx.
