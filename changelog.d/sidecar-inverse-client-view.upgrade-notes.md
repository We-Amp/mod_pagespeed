- **ASP.NET Core package behind a proxy or TLS terminator: list the proxy for
  `UseForwardedHeaders()`.** Optimized requests are now treated as all other
  requests: the app accepts `X-Forwarded-For`, `X-Forwarded-Proto` and
  `X-Forwarded-Host` only from a proxy named in `KnownProxies` or
  `KnownNetworks`, as ASP.NET Core requires for any app behind a proxy. From
  .NET 10 the second list is named `KnownIPNetworks`, and the old name gives a
  build warning there. Before, optimized requests were accepted without it. An
  app that worked only because of that shows it after the upgrade on its pages:
  a redirect loop with `UseHttpsRedirection()`, links that start with `http://`,
  or the proxy's address in place of the visitor's. List the proxy before you
  upgrade. Where its address is not known in advance, as with some load
  balancers and container platforms, clear both lists and make sure the app can
  only be reached through the proxy. There is no setting that brings the old
  behaviour back.
- **ASP.NET Core package: send what the app gives only to some client addresses
  with `Cache-Control: private` or `no-store`.** The optimizer is a shared
  cache: it keeps a stylesheet, script or image that such a cache may keep, and
  gives it to every visitor. A file without a `Cache-Control` header is one of
  those. So a rule by client address in the app needs that header too, also when
  the app refuses everyone else, and `ExcludePaths` is not enough for files.
  This is not new in this version. The README shows how to add the header to
  static files. Adding the header does not remove copies that are already
  stored: if you add it after the upgrade, then also empty the optimizer's cache
  folder (`Cache.FileCachePath`) while the app is stopped, and a CDN in front of
  the app. The app sees the optimizer's own requests from the address
  `224.0.0.0`; do not admit that address to such a file.
