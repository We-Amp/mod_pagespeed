- The cache page of the admin console shows the number of entries and of full
  buckets for the main cache file and the small-object file separately, how
  many bytes of old cache files were removed, and how often a cache file was
  opened without a file lock.
- When `DaemonVolumePath` still names a directory that the optimizer has left
  after an upgrade, the log and the admin console say so and name the path to
  set. The web server starts, with in-place optimization off.
- **The admin console says when the web server cannot use the optimizer's
  cache.** When a web server process has not been able to open it for two
  minutes, the Overview shows since when, why, and what to do. The finding
  goes away by itself once the cache is in use again. The same state is in five
  new statistics, `optimizer_volume_*`. On IIS, responses to local requests
  also carry `X-Pagespeed-Init-Status: daemon-volume-unavailable`.
