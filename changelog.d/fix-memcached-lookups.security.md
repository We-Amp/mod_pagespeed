- **Fixes a denial of service with memcached.** With `MemcachedServers` set, a
  web server process could stop serving until it was restarted. Lookups and
  stores now also wait at most `MemcachedTimeoutUs` for their turn to use
  memcached, and a value from 1 to 999 counts as 1000. Sites that do not set `MemcachedServers`
  are not affected. Affected: 2.13.0 and earlier. Update recommended.
