- A request no longer waits for minutes while another process creates the
  optimizer's cache file. It waits at most 250 milliseconds, is served without
  the optimizer, and the module tries again about once a minute.
- When the module was upgraded before the optimizer had restarted, in-place
  optimization stayed off until the web server was restarted. It now turns on
  by itself once the upgraded optimizer runs.
- A `FileCacheSizeKb` that is negative or too large to express in bytes is now
  replaced by the nearest valid value, with a warning in the log.
