- **The HTML cache logs a failed purge-epoch read or write.** When the per-site
  purge-epoch file beside the cache volume cannot be read or written, the
  server's error log now gets a warning naming the site, the volume, the
  operation and the optimizer library's error. Each operation logs once until
  it succeeds again, and reads and writes are limited separately, so a run of
  failed writes does not hide a failed read.
  Before, a failed write was visible only in `daemon_html_epoch_write_failed`,
  and a failed read, which counts every cached page of the site as purged,
  left no trace.
