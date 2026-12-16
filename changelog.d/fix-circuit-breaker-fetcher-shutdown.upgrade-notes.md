- **Envoy: if your filter configuration has a `circuit_breaker` block, it
  now takes effect.** The breaker is off when the block is absent; a block
  without `enabled` turns it on. One breaker covers all origins: after
  `failure_threshold` consecutive failed fetches of resources to optimize
  (default 5), from any origin, PageSpeed stops those fetches on every site
  this Envoy serves, until test fetches succeed `success_threshold` times
  (default 2) after `timeout_ms` (default 30000). Server errors and failed
  fetches count as failures; 4xx responses do not. While it is open,
  resources that need a new fetch are left unoptimized; optimized resource
  URLs that were already handed out are still served, and HTML and proxied
  requests are not affected. PageSpeed's admin and health replies carry an
  `X-PageSpeed-Degraded` header meanwhile, and the breaker logs each change
  of its state, not each fetch. Remove the block, or set `enabled: false`,
  to keep the previous behaviour.
