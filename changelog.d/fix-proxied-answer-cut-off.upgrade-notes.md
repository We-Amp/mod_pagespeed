- **`MapProxyDomain` on nginx and Apache: files that were cut short are now
  errors.** If the origin needs more than 5 seconds to send a file, visitors got
  only the first part of it, with status 200. They now get an error. For sites with
  large or slow files, raise `FetcherTimeOutMs`, in milliseconds, in the server or
  virtual host: `pagespeed FetcherTimeOutMs 60000;` on nginx,
  `ModPagespeedFetcherTimeOutMs 60000` on Apache. It applies to everything the
  module fetches for that server. Files over 256 MB cannot be passed on this way,
  whatever the setting; use `proxy_pass` or `ProxyPass` for those.
