- **Purging a URL, or the entire cache, from the admin console now also clears
  the optimized copies of CSS, JavaScript and images kept for in-place
  optimization, on every host that uses the optimizer.** Other server
  processes follow within `CacheFlushPollIntervalSec`. A purged file is served
  through the ordinary path until the optimizer has checked it again and made
  a new optimized copy. After a few hundred URL purges, older optimized files
  are refreshed once. Two new statistics: `ipro_daemon_fallthrough_purged`
  counts requests whose optimized copy was older than a purge, and
  `ipro_daemon_purge_epoch_read_failed` counts failed reads of a site's last
  purge time; while those reads fail, the site's optimized files are not
  served.
