- If servers share a `FileCachePath` with different values for
  `FileCacheSizeKb` or `FileCacheSmallTierPercent`, the cache can be larger
  after the upgrade, up to the largest value configured for that path. It then
  starts empty once, and the old cache file stays in the directory. A server
  that sets no size counts with the default of 1 GB. Give a server its own
  `FileCachePath` to size its cache separately.
