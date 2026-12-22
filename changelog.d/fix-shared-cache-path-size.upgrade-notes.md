- If servers share a `FileCachePath` with different values for
  `FileCacheSizeKb` or `FileCacheSmallTierPercent`, the size of the cache can
  go up or down with the upgrade: it is now the largest value set for that
  path, and the default (1 GB, 10 percent) only if no server sets one. For
  example, a size set in one virtual host now also applies to the servers on
  the same path that set none. When the size changes, the cache starts empty
  once, and the old cache file stays beside the new one for now, so the
  directory needs room for both. To choose the size yourself, set it once at
  the top level, or give a server its own `FileCachePath`.
