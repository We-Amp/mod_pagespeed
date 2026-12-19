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
- **The admin console is redesigned.** The Cache page has Summary, Storage
  and Purge tabs, the HTML cache report has a page of its own, Graphs is in
  the sidebar and draws from zero with server restarts marked, Histograms
  draws each distribution on one time axis, and every page fits a phone.
- **Breaking for scripts that read the optimizer cache lookups:** when the
  optimizer returns no record for a URL, the admin console's
  `v1/daemon/cache/alternates` and `v1/daemon/cache/content` paths now answer
  404 with the reason code `no_record_returned` instead of `not_in_index`. The
  new code makes no claim that the URL was never stored. A script that
  checks for `not_in_index` must check for `no_record_returned`.
