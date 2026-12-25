- **The guides for customers are on [modpagespeed.com/docs](https://modpagespeed.com/docs/).** The files with
  the same names in `docs/` now only point there, except `docs/install-nginx.md`.
- **The help text of `DaemonHtmlCacheIgnoreCookie` says which names are refused.** It said that every session
  cookie name is. Only well-known names such as `PHPSESSID` are. Some others, such as `sid`, are accepted with a
  warning and have no effect. Any other cookie you name is ignored, so do not name a session cookie of your own
  application.
