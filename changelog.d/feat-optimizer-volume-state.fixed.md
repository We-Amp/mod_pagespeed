- On IIS, a configuration change could in rare cases crash the worker process
  while the HTML cache was in use. The module now stops its background work for
  a site before it releases that site's previous configuration.
