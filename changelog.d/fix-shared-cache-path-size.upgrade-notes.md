- If servers share a `FileCachePath` with different values for
  `FileCacheSizeKb` or `FileCacheSmallTierPercent`, the size of the cache can
  go up or down with the upgrade: it is now the largest value set for that
  path, and the default (1 GB, 10 percent) only if no server sets one. For
  example, a size set in one virtual host now also applies to the servers on
  the same path that set none. The directory needs room for the old and the new
  cache file until the old one is removed. Apache, nginx and Envoy remove it at a
  start or reload when no process has it open any more, on local file systems
  only. On IIS, and on a network file system, delete the old file yourself. To
  choose the size yourself, set it once at the top level, or give a server its
  own `FileCachePath`.
