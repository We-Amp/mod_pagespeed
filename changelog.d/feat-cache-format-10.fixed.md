- A request no longer waits for minutes while another process creates the
  optimizer's cache file. It waits at most 250 milliseconds, is served without
  the optimizer, and the module tries again about once a minute.
- When the module was upgraded before the optimizer had restarted, in-place
  optimization stayed off until the web server was restarted. It now turns on
  by itself once the upgraded optimizer runs.
- A `FileCacheSizeKb` that is negative or too large to express in bytes is now
  replaced by the nearest valid value, with a warning in the log.
- In-place optimization no longer turns itself off until the next restart when
  the optimizer replaces its cache file, or changes the cache size, while the
  web server is opening that file.
- After a purge of the whole cache, a cache file of an earlier size beside the
  current one no longer keeps in-place optimization off.
- On IIS, a configuration change could in rare cases crash the worker process
  while the HTML cache was in use. The module now stops its background work for
  a site before it releases that site's previous configuration.
