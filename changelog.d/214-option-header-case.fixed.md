- **PageSpeed option headers work in any case.** Options sent as request or
  response headers, such as `PageSpeedFilters`, were ignored when the header
  name arrived in lower case, as it always does over HTTP/2 and on Envoy.
  Clients can now switch filters by header on HTTP/2 sites too, as they
  already could by query parameter; `RequestOptionOverride` limits this as
  before. Such request headers are still passed on to the origin server.
