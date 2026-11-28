- **Expected misses no longer look like errors in the log.** A request for a
  `.pagespeed.` URL whose original the origin answers 404 or 410 for (common
  for old URLs that crawlers keep requesting) now logs one info line,
  "serving 404: original of <url> no longer exists", instead of three
  warnings. On Apache it is still counted in `resource_404_count`, as on
  nginx and Envoy, without a log line of its own. Any other answer for the
  original still logs a warning: a different 4xx (such as 401, 403 or 429)
  with its status, and a failed fetch (a 5xx, a connection error, a timeout)
  as before. A cache-extended URL whose input already has a long lifetime
  logs "not cache-extended: already has a long lifetime" at info instead of
  a "failed while fetching" warning.
