- **The cache has a new file format, and starts empty once after the
  upgrade.** This applies to the module's own cache and to the optimizer's
  cache, which moves from `/var/cache/pagespeed-optimizer/v3` to `v4`.
  Results that are kept in a shared Redis or memcached server are built again
  too. The first visits after the upgrade are slower.
- **Old cache files are removed.** When Apache, nginx or Envoy starts or
  reloads, it deletes cache files in its `FileCachePath` that an earlier cache
  format left behind, and files of another cache size that were not written
  for 24 hours. A file that a process has open always stays, so after a
  graceful reload the old file goes at a later start or reload. This works on
  local file systems only. On IIS it applies to the per-site directories the
  module makes itself, not to a `FileCachePath` you set for a site.
- **An optimizer cache that does not match no longer keeps the web server from
  starting.** When the optimizer has no cache file of the size it publishes,
  or that file is damaged, in-place optimization stays off, the log says why,
  and it comes on by itself once the file is usable. On IIS the site serves
  normally with in-place optimization off. The module never creates or removes
  a cache file in the optimizer's cache directory any more.
