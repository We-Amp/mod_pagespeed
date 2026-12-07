- **`DaemonHtmlCacheAgentDefaultMaxAge` also stores pages that send only
  validators.** A page whose only caching-related headers are `ETag` and/or
  `Last-Modified` (no `Cache-Control`, targeted `...Cache-Control`,
  `Edge-Control`, `Expires`, `Pragma`, `Surrogate-Control` or
  `X-Accel-Expires`, from the origin or the server configuration) was stored
  with no lifetime, so the HTML cache never answered from it. With the setting
  on, such a page, requested anonymously, is now stored with the setting's
  lifetime for agents, as a page with no caching header is; it keeps its
  validators, and every other refusal still applies. This includes the static
  `.html` files IIS serves with an `ETag` and `Last-Modified` by default. The
  new `daemon_html_would_store_validators_only` (inside
  `daemon_html_would_store`) counts the pages stored with no lifetime this way
  when the setting does not apply, for example in `report-only`.
