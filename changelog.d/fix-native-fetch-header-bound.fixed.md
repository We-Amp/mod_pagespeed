- Responses fetched with `UseNativeFetcher on` now have the same total
  response-header size limit as the default fetcher; a response whose headers
  are over the limit fails the fetch.
