- **`DaemonHtmlCacheAgentDefaultMaxAge` covers more pages after upgrading.** A
  site that already sets it now also stores pages that send an `ETag` or
  `Last-Modified` and no caching header: HTML from frameworks that send an
  `ETag` with no `Cache-Control` (Express `res.send`, for example) starts
  being answered to agents from the cache for the setting's number of
  seconds. To see which pages this adds before upgrading, run the new version
  in `report-only`, or with the setting at 0, and read
  `daemon_html_would_store_validators_only`.
