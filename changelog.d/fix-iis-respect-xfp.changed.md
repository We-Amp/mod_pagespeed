- **IIS now follows `RespectXForwardedProto` like Apache and nginx.** The
  `X-Forwarded-Proto` request header sets the scheme of the page URL only when
  `pagespeed RespectXForwardedProto on` is set, and only for the values
  `http` and `https` (case-insensitive); any other value is ignored and a
  warning is logged, as on Apache and nginx. On IIS the header changes only
  the scheme: the port the request came in on stays in the URL unless it is
  the default one for the connection (80 for http, 443 for https).
