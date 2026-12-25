- **ASP.NET Core package: the app starts with `Cache.LogDirectory` set.** With a
  log directory of its own, the app stopped at startup because the bundled nginx
  looked for a folder that did not exist.
