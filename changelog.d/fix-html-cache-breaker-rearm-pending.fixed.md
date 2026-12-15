- **An HTML cache breaker re-arm now reports its real outcome.** An automated
  re-arm (`/pagespeed_admin/html_cache_breaker?rearm=...`) that arrived just
  after a trip could report success without taking effect, leaving the HTML
  cache off. It now answers `refused` with the trip to name, or re-arms when
  it names that trip. If that trip cannot be saved yet, the re-arm answers
  `failed` (`"success": false`), so a script knows to retry.
