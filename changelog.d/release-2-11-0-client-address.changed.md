- Requests the module proxies for `MapProxyDomain` no longer pass on the
  visitor's client-address headers to the mapped origin, as they already do
  not pass on cookies and credentials. `X-Forwarded-Proto`,
  `X-Forwarded-Host` and `Via` are still passed on.
