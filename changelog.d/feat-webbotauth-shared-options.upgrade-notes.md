- **nginx: one cold cache start for servers that set WebBotAuth options.**
  The observe-only `WebBotAuth*` options (every one except
  `WebBotAuthBotDetection`) no longer count towards the configuration
  signature, because they do not change the optimized output. A server block
  that sets any of them gets a new signature once after the upgrade, so its
  cache starts cold once and its optimized resources are rebuilt. Responses
  are unchanged, and nothing needs to be done.
