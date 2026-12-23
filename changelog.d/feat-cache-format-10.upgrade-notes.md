- **Upgrade the module and the optimizer together**, then restart the web
  server. With only one of them upgraded, in-place optimization stays off.
- **nginx with the optimizer: change one line.** If you followed our
  installation guide, your nginx configuration contains
  `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache;`. The
  packages do not change it. After the upgrade, change it everywhere it occurs
  to `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;`, and
  restart nginx, then `pagespeed-optimizer`. Until then pages are served and
  rewritten as before, but images, stylesheets and scripts requested at their
  own address are not optimized, and the error log names the new path. An
  Apache `pagespeed_daemon.conf` that you edited needs the same change from
  `v3` to `v4`. Nothing to change on Apache with the packaged file, on IIS, or
  on nginx without that line.
- **The disk needs room for the old and the new cache files** until the old
  ones are removed, which can be up to twice the configured cache size. If
  there is too little room, stop the web server and delete the old cache files
  before you start the new version.
- **Give each web server its own `FileCachePath`.** If two servers share one
  and only one of them is upgraded, the other starts with an empty cache when
  it was stopped while the upgraded one started.
- After a rollback the cache starts empty again.
