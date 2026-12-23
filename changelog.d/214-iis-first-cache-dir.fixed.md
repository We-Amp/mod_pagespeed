- **IIS: a new site uses its disk cache right away.** After a fresh install,
  or for a site added later, the first worker process started the cache before
  the site's cache directory existed. It then kept optimized files in memory
  only, until the application pool restarted.
