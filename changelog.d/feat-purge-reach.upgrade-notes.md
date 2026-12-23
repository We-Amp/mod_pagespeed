- **The module requires optimizer C API 1.14 or later (packages ship a
  matching optimizer).** With an older optimizer library, or one that lacks the
  per-site purge calls, the web server starts without the optimizer, and the log
  names the version it found or the call it lacks. Optimizer releases from
  2.11.0 on do have these calls, but with an optimizer older than 2.14.0
  in-place optimization stays off, because its cache has another file format.
- **Breaking for scripts that read the optimizer cache lookups:** for a URL the
  optimizer returns no record for, the admin console's
  `v1/daemon/cache/alternates` and `v1/daemon/cache/content` paths now answer
  404 with the reason code `no_record_returned` instead of `not_in_index`. The
  new code makes no claim that the URL was never stored.
