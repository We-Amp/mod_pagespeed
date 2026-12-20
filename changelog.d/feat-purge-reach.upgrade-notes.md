- **The module requires optimizer C API 1.14 or later (packages ship a
  matching optimizer).** A module paired with an older optimizer library, or
  with one that lacks the per-site purge calls, is refused at startup with a
  log line that names the version it found or the call it lacks. Optimizer
  releases from 2.11.0 on meet it.
- **Scripts that read the admin console's optimizer cache lookups:** a URL
  the optimizer returns no record for now answers 404 with the reason code
  `no_record_returned` instead of `not_in_index`.
