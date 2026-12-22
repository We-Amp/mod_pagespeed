- **The cache has a new file format, and starts empty once after the
  upgrade.** This applies to the module's own cache and to the optimizer's
  cache, which moves from `/var/cache/pagespeed-optimizer/v3` to `v4`.
- **Old cache files are removed.** When Apache, nginx or Envoy starts or
  reloads, it deletes cache files in its `FileCachePath` that an earlier cache
  format left behind, and files of another cache size that were not written
  for 24 hours. A file that a process has open always stays, so after a
  graceful reload the old file goes at a later start or reload. This works on
  local file systems only. On IIS it applies to the per-site directories the
  module makes itself, not to a `FileCachePath` you set for a site.
