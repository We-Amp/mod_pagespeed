- With `EnableCachePurge on`, a `cache.flush` file that is still in the
  `FileCachePath` directory counts from this version on. The cache starts empty
  after this upgrade, so a file with a time in the past has nothing to flush. If
  its modification time is in the future, the cache is emptied again when that
  time comes, and until then the log has a warning: remove such a file before the
  upgrade.
