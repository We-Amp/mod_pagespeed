- **Some settings no longer reach further than the site they are written for.**
  This concerns servers that host sites of several owners, nginx with
  `UseNativeFetcher` and `FetchProxy` together, and `LoadFromFile` with a
  directory that several people can upload files to. In Apache, `CacheFragment`,
  `DownstreamCachePurgeLocationPrefix`, `ProxySuffix` and
  `RemoteConfigurationUrl` no longer have an effect in `.htaccess`. Each
  `MapOriginDomain` keeps its own host header, also when several map to the same
  server. Affected: 2.13.0 and earlier. Update recommended.
