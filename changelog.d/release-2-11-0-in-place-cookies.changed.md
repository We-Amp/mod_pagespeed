- **In-place optimization no longer optimizes responses that set a cookie, and
  adds its shared-cache lifetime (`InPlaceSMaxAgeSec`) only to responses a
  shared cache may keep for other visitors.** A response with `Set-Cookie` is
  served as the origin sent it. The `s-maxage` is added only to a successful
  response that a shared cache may keep for other visitors under the origin's
  own caching headers. An optimized resource whose options came from request
  headers or cookies is served with `private` and no longer than the implicit
  cache lifetime. When the module proxies resources (for example through
  `MapProxyDomain`), a response that sets a cookie is fetched from the origin
  for every request. On nginx and Apache, a stylesheet, script or image that
  states no cache lifetime and is requested with a cookie is not optimized in
  place; give such resources a `max-age` or `Expires` to have them optimized
  for all visitors. The HTTP cache starts empty after the upgrade.
