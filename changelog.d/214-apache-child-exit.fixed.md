- On Apache, a child process that ended while the HTML cache was in use could
  in rare cases crash on its way out, mostly with a slow disk and the prefork
  MPM. The child now stops its background work first, for at most two seconds.
