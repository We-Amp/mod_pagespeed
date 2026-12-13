- nginx: when a `server` block has the module on but no `FileCachePath`,
  `nginx -t` now reports `FileCachePath must be set`. The "even for standby"
  wording is used only for `pagespeed standby;`. The configuration is refused
  in both cases, as before.
