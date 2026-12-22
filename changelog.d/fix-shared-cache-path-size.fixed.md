- Servers (virtual hosts) that share a `FileCachePath` but have different
  values for `FileCacheSizeKb` or `FileCacheSmallTierPercent` now always share
  a cache with the largest value that one of them sets; the default counts
  only when none of them sets the option. Before, the server that was set up
  first decided, and that could change with every restart, which also started
  a new, empty cache. A warning in the log reports servers that set a smaller
  value than the one used.
