- **With an optimizer library that publishes C API 1.18,
  `DaemonHtmlCache serve-cached-html` with `DaemonHtmlCacheServeScope agents`
  answers agents a stored page past a shorter origin lifetime, up to
  `DaemonHtmlCacheMaxAge`.** A stored page past its lifetime is also removed
  when its origin now answers with something the cache would not store, or
  with a redirect or a 4xx other than 429. Removal on these answers applies
  only while `DaemonHtmlCacheGrace` is not 0. On IIS the same applies to
  Markdown copies under `serve-variants` too. Other modes are unchanged. Set
  `DaemonHtmlCacheGrace 0` to keep the earlier behaviour. With an older
  library nothing changes.
