- **cPanel (EasyApache 4) package: the module's admin, console, statistics and
  message pages are closed until you open them.** On a server that several people
  have an account on, one of them could open these pages and see the
  configuration, statistics and log lines of all sites. With `EnableCachePurge on`
  they could also empty the cache. The `PURGE` method needs a rule of its own, see
  the upgrade notes. Only the package `ea-apache24-mod_pagespeed` is affected.
  Affected: 2.13.0 and earlier. Update recommended. If you ever changed
  `pagespeed.conf`, the update keeps your file: then also add the six `Disallow`
  lines in the upgrade notes. Those work on older versions too.
