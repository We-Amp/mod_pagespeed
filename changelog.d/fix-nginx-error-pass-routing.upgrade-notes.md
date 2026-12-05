- nginx: on a site whose configuration answers requests before
  mod_pagespeed does and passes them on through an internal redirect (for
  example a `return` combined with `error_page ... = @name`), URLs of
  optimized resources (names containing `.pagespeed.`) and `MapProxyDomain`
  paths reached that way now get the server's own response instead of the
  module's. To check, look for `return` that applies to those
  URLs together with an `error_page` that sends them to another location,
  and request a page's optimized resources after the upgrade. To fix,
  exempt those URLs from the rule, for example with a
  `location ~ "\.pagespeed\."` that does not return.
- nginx: where a location that URLs of optimized resources fall under has
  `pagespeed off` and passes requests on to another location where the
  module is on (with `try_files`, or with `error_page` and a bare `=`),
  those URLs now get the other location's own response, so the pages lose
  their optimized stylesheets, scripts and images. To fix, use
  `pagespeed standby` instead of `pagespeed off` in the first location: it
  serves optimized resources and rewrites nothing.
