- **Quieter, more accurate log messages.** A slow file operation (over
  `SlowFileLatencyUs`) is now logged once, as a warning rather than an error,
  without the trailing newline that added an empty entry to the message
  history. `DaemonHtmlCache` no longer reports "serving is unavailable ()"
  with an empty reason. The per-request filter-setup and resource-fetch
  success lines are now debug output. On Apache, a request whose last path
  segment names an admin handler (`mod_pagespeed_statistics` and similar),
  on a path with no such handler configured or where the matching
  `*Domains` setting refuses access, is answered 404 instead of 403, as on
  nginx and IIS, without the "AH00132 ... (null)" error line.
