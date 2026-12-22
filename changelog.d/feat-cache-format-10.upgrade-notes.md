- **Upgrade the module and the optimizer together**, then restart the web
  server. With only one of them upgraded, in-place optimization stays off.
- **If you edited the optimizer's cache path, change `v3` to `v4`.** This is
  `DaemonVolumePath` in your nginx configuration or in
  `pagespeed_daemon.conf`: `/var/cache/pagespeed-optimizer/v4/cache`.
- **The disk needs room for the old and the new cache files** until the old
  ones are removed, which can be up to twice the configured cache size. If
  there is too little room, stop the web server and delete the old cache files
  before you start the new version.
- **Give each web server its own `FileCachePath`.** If two servers share one
  and only one of them is upgraded, the other starts with an empty cache when
  it was stopped while the upgraded one started.
- After a rollback the cache starts empty again.
