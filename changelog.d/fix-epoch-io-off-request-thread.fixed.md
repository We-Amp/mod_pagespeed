- **Apache and IIS requests no longer wait for the HTML cache's periodic
  work.** With the HTML cache in a serving mode, the periodic purge poll,
  statistics and circuit-breaker checks read and write the site's
  purge-epoch file and the breaker record. They ran on whichever request
  found them due, so on a slow disk that request could wait seconds for the
  file lock and flush. They now run on a background thread in each server
  process, as on nginx.
