- **A session-shaped `DaemonHtmlCacheIgnoreCookie` entry now logs a warning.**
  From the optimizer release that carries cookie-rule version 2, the HTML
  cache treats the exact names `sid`, `auth`, `token` and `jwt` (in any
  case) and session names written with `.` for `_` or the reverse, such
  as `connect_sid`, `laravel.session` or `wordpress.logged_in_<hash>`, as
  session cookies, which are never ignored. A `DaemonHtmlCacheIgnoreCookie`
  entry naming such a cookie is still accepted, so the configuration keeps
  loading, but it has no effect:
  on Apache, nginx and IIS the server now logs one warning naming the entry
  when it applies its HTML cache settings. A prefix entry (ending in `*`)
  logs a warning too, since a session cookie it matches is still never
  ignored. An entry that was refused before is refused as before. The first
  time a server runs with that optimizer release, each stored page is
  recorded again once before it is served.
