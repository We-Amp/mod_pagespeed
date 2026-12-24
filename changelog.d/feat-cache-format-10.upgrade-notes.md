- **Upgrade the module and the optimizer together**, then restart the web
  server. With only one of them upgraded, in-place optimization stays off.
- **nginx with the optimizer: change one line.** If you followed our
  installation guide, your nginx configuration contains
  `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v3/cache;`. The
  packages do not change it. After the upgrade, change it everywhere it occurs
  to `pagespeed DaemonVolumePath /var/cache/pagespeed-optimizer/v4/cache;`, and
  restart nginx, then `pagespeed-optimizer`. Until then pages are served and
  rewritten as before, but images, stylesheets and scripts requested at their
  own address are not optimized. When nginx starts, it then reports "in-place
  optimization is OFF" and names the new path: in the error log, or in the
  journal (`sudo journalctl -u nginx`) with the nginx of Debian and Ubuntu. An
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
- **Memcached and Redis keep what the old version stored for a while.** The new
  version does not read it. Memcached drops it when it needs the room, and Redis
  after `RedisTTLSec`. Without that setting, Redis only drops it when it has a
  memory limit and an eviction policy such as `allkeys-lru`. With a memory limit
  and the default policy, a full Redis refuses new entries. Without such a
  policy, clean up once no server uses the old version any more. If only
  mod_pagespeed uses this Redis database, delete every key that does not start
  with `v10/`. If other applications use it too, do not delete by that rule:
  their keys do not start with `v10/` either.
- Servers of the old and the new version can share one memcached or Redis. Each
  version only sees what it stored itself.
- After a rollback the file cache starts empty again. In memcached and Redis the
  old version finds its own entries again, also those that you purged in the
  meantime.
