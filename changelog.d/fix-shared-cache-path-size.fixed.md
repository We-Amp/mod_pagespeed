- Servers (virtual hosts) that share a `FileCachePath` but set different
  values for `FileCacheSizeKb` or `FileCacheSmallTierPercent` now always share
  a cache with the largest of those values. Before, the server that was set up
  first decided, and that could change with every restart, which also started
  a new, empty cache. The log has one warning for each server that gets a
  larger cache than it asked for.
