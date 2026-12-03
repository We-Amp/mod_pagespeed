- **A session-shaped `DaemonHtmlCacheIgnoreCookie` entry now logs a warning
  (HTML cache, experimental).**
  With the optimizer library released with this release or later, the HTML
  cache treats the exact names `sid`, `auth`, `token` and `jwt` (in any
  case) and session names written with `.` for `_` or the reverse, such as
  `connect_sid`, `laravel.session` or `wordpress.logged_in_<hash>`, as
  session cookies, which are never ignored. A `DaemonHtmlCacheIgnoreCookie`
  entry naming such a cookie is still accepted, so the configuration keeps
  loading, but it has no effect: on Apache, nginx and IIS the server logs
  one warning naming the entry when a worker or child process sets up its
  HTML cache (not during `nginx -t` or `apachectl -t`). A prefix entry
  (ending in `*`) logs an informational note, since it may match
  session-shaped names, which are never ignored; it keeps working for the
  names that are not. With an older optimizer library such entries are
  accepted silently and still take effect. An entry that was refused before
  is refused as before. The first time a server runs this release with that
  optimizer library, each stored page is recorded again once before it is
  served (twice if the module and the library are upgraded separately).
