- A client-address header added to the module's own fetches with
  `CustomFetchHeader` is now honoured by mod_remoteip (Apache) and realip
  (nginx) for those fetches, so access rules judge them by that address.
- If a front proxy on the same host passes the client address to this
  server, use a standard client-address header such as `X-Forwarded-For` or
  `X-Real-IP` for `RemoteIPHeader` (Apache) or `real_ip_header` (nginx).
