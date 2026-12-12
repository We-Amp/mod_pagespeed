- **IIS now follows `RespectXForwardedProto` like Apache and nginx.** The
  `X-Forwarded-Proto` request header sets the scheme of the page URL only when
  `pagespeed RespectXForwardedProto on` is set, and only for the values
  `http` and `https` (in any case); any other value is ignored and a warning
  is logged. The header changes only the scheme: a port other than the
  connection's default stays in the URL, as on Apache and nginx.
