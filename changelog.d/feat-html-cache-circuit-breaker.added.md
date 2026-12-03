- **The HTML cache (experimental) stops serving a site by itself when an invariant check fails
  (circuit breaker).** The first time a check that correct code never fails
  moves for a site, the site drops to a safer mode: to `report-only` (nothing
  served from the cache, Markdown copies included, and nothing stored) when a
  stored page could have reached another client, or to `serve-variants`
  (Markdown copies still served) when the path that answers with stored pages
  misbehaved. The trip applies at once in the server process that saw it, and
  every other process serving the site reads it again before it decides its
  first request more than five seconds (the purge-poll interval when shorter, at
  least one second) after its last read. It is kept in a small file beside the
  optimizer's volume, so restarts, configuration reloads and package upgrades do
  not clear it; a file that cannot be read counts as tripped. One error line is
  logged per trip, and the HTML cache panel of the admin console shows what
  tripped, when, the mode it dropped to, and a re-arm action. Re-arming names
  the trip it clears and is refused if a newer one landed since; re-arming the
  stronger class also purges the site's stored pages. A purge request can re-arm
  as well (`rearm=<generation>:<trip time>`). Deleting the trip file or changing
  the volume path starts from not tripped. New counters report trips by class,
  re-arms made and refused, unreadable records and failed writes.
