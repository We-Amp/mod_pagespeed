- **A failed purge-epoch read is counted, and purge-epoch failures are logged
  again while they last.** The new statistic `daemon_html_epoch_read_failed`
  counts failed reads of the site's purge-epoch file beside the cache volume;
  while reads fail, the site's cached pages count as purged. The warning for a
  failed purge-epoch read or write is now logged at most once a minute per
  server process for as long as the failures continue, instead of once until
  the operation succeeds. Reads and writes keep separate limits, so failing
  writes do not hide a failing read.
