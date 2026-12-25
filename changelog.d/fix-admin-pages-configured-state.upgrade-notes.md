- nginx: the statistics, console, admin and messages paths and the purge method
  now answer only where the configuration has the module on for that `server`
  block or `location`. Elsewhere they are a 404, or a 405 for the purge method.
  If you read the messages path or purge on a site where the module is not on,
  use a site where it is.
