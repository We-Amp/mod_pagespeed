- **IIS: a site's statistics history no longer starts over when its log is
  full.** With `StatisticsLogging` on, the log of one site could not be
  shortened at its size limit (`StatisticsLoggingMaxFileSizeKb`), so the
  console's graphs for the site lost their history, and the log looked empty in
  Explorer. It is now a normal file, `stats_log_<site>_<port>`; the history
  logged before the upgrade is not carried over. The file `stats_log_<site>`
  of an earlier version is no longer used and may be deleted.
