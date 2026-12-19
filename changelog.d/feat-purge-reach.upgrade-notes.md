- **The module requires optimizer C API 1.14 or later (packages ship a
  matching optimizer).** A module paired with an older optimizer library, or
  with one that lacks the per-site purge calls, is refused at startup with a
  log line that names the version it found or the call it lacks. Optimizer
  releases from 2.11.0 on meet it.
