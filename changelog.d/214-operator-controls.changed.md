- On a console with `PublicAdminAccess on`, purging a URL and deleting a cache
  entry are only accepted from the server itself. On Envoy no request counts as
  coming from the server itself. `BlockPurges none` allows them from everywhere
  again. A list with `console` in it, or `all`, refuses them for
  everyone, also for an administrator who opens the console on the server itself.
  Touching `cache.flush` in the `FileCachePath` directory still empties the cache
  there.
- The response to a request with `Cache-Control: no-store` is not stored for
  files either, as it already was not for pages. The request may still be answered
  from what is stored.
- `DaemonServeHonorRequestFreshness` is now an older name for a part of
  `IgnoreClientDirectives`: `on` takes `reload-files` off the list, `off` puts it
  on. Existing configurations keep working.
- Touching `cache.flush` in the `FileCachePath` directory now empties the cache
  with `EnableCachePurge on` as well, and purging a URL afterwards does not undo
  it. A file whose time is in the future is applied when that time comes. If
  `CacheFlushFilename` names `cache.flush` while `EnableCachePurge` is on, the
  file holds the purge record and touching it still does nothing: a warning at
  the start says so. Remove that line to be able to empty the cache with
  `cache.flush`, above all where `BlockPurges` refuses purges.
