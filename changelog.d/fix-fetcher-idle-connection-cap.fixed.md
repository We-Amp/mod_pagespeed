- **Apache prefork: the module's resource fetches no longer hold server
  children idle for seconds.** The fetcher used to keep a finished fetch's
  connection open for reuse for up to about two minutes. On the prefork MPM
  each such connection to your own server held a whole child process until
  `KeepAliveTimeout` ran out, plus up to about 2 seconds of lingering close,
  so a burst of fetches after a restart or cache flush could exhaust a small
  pool and make later fetches time out, leaving rewrites incomplete. Under
  prefork the module now closes a fetch connection after one second without
  use; the only cost is a new connection for a fetch that follows a quiet
  second. The worker and event MPMs, nginx, Envoy and IIS are unchanged.
