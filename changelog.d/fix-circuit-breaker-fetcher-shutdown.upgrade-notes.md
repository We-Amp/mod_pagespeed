- **Envoy: if your filter configuration has a `circuit_breaker` block, it
  now takes effect.** After the configured number of consecutive failed
  resource fetches, resource fetches to every origin are skipped until,
  after `timeout_ms`, test fetches succeed again; PageSpeed's admin and
  health replies carry an `X-PageSpeed-Degraded` header while fetches are
  skipped. One breaker covers all origins. Proxied requests and HTML
  responses still pass through. Remove the block, or set `enabled: false`,
  to keep the previous behaviour.
