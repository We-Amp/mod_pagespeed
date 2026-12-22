- **The admin console says when the web server cannot use the optimizer's
  cache.** When a web server process has not been able to open it for two
  minutes, the Overview shows since when, why, and what to do. The finding
  goes away by itself once the cache is in use again. The same state is in five
  new statistics, `optimizer_volume_*`. On IIS, responses to local requests
  also carry `X-Pagespeed-Init-Status: daemon-volume-unavailable`.
