- **Expected misses no longer look like errors in the log.** A request for a
  `.pagespeed.` URL whose original the origin answers 404 or 410 for (common
  for old URLs that crawlers keep requesting) no longer logs three warnings.
  It logs "serving 404: original of <url> no longer exists" at info, and on
  Apache the `resource_404_count` line, which keeps the exact request path,
  is logged at info too. Any other answer for the original still logs a
  warning: a different 4xx (such as 401, 403 or 429) with its status, and a
  failed fetch (a 5xx, a connection error, a timeout) as before. A
  cache-extended URL whose input already has a long lifetime logs "not
  cache-extended: already has a long lifetime" at info instead of a "failed
  while fetching" warning.
