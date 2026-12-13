- **nginx fetches remote bot-signature key directories only from worker
  processes.** With Web Bot Auth or RSL key-directory warming on and a
  `proxy_cache_path` configured, nginx's cache manager and cache loader
  processes also started a key-directory warmer and fetched the remote key
  directory on its refresh schedule, though they serve no requests. Only the
  worker processes start the warmer now, so there are fewer outbound fetches.
