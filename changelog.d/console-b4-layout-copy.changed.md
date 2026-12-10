- **Console tables and labels read better at common widths.** On Savings,
  the per-host table takes the full width below 1200 px instead of breaking
  host names into fragments, and a figure keeps its unit on one line. The
  optimizer's by-type table no longer breaks "JavaScript", long URLs wrap
  inside their own column, and the rule pack decision log keeps each
  decision on one line (a long host or path is shortened, with the full
  value on focus or as its tooltip). The HTML cache report uses the
  console's list and table styles, with its settings under their own
  heading. Histograms show a percentile only as precisely as its bucket
  allows: the value in a narrow bucket, "under N" or the bucket's range in a
  wide one, and a dash for a value outside the recorded range; every
  histogram names its unit, and the table fits a 1440 px window (narrower
  windows scroll it sideways within its frame). Labels use sentence case,
  the backend cache statistics write counts with thousands separators, log
  times say which time zone they are in and show the module's messages to
  the second, and time bases read "For 6 h 50 min, since the web server
  restart or reload". The top bar shows the module's full release,
  pre-release label included. The Overview tile once called "Resource fetch
  failures" is now "Resources not usable for optimization", which is what
  its counter holds: failed fetches and answers that could not be cached,
  remembered ones included, with the two parts shown where the module counts
  them.
