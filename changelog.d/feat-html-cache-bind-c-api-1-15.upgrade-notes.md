- **The cached HTML mode and the credentialed policy of the HTML cache
  (experimental) need optimizer C API 1.15.** With an older optimizer library neither `serve-variants` nor
  `serve-cached-html` stores or serves anything (see the entry on serving
  from the HTML cache), and `DaemonHtmlCacheCredentialed`,
  `DaemonHtmlCacheIgnoreCookies` and `DaemonHtmlCacheIgnoreCookie` have no
  effect. Upgrade the optimizer first, then the module.
