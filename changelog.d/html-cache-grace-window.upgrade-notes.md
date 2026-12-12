- **With an optimizer library that publishes C API 1.18,
  `DaemonHtmlCacheServeScope agents` answers agents a stored page past a
  shorter origin lifetime, up to `DaemonHtmlCacheMaxAge`.** A stored page past
  its lifetime is also removed when its origin now answers with something the
  cache would not store, or with a redirect or a 4xx other than 429. Set
  `DaemonHtmlCacheGrace 0` to keep the earlier behaviour. With an older
  library nothing changes.
