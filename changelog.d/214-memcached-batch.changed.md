- **Lookups of many keys in memcached go in groups of 16,** so that other
  lookups can get their turn in between. When a server does not answer, or
  refuses the connection, the rest of the lookup counts as not found. A server
  that accepts connections and never answers now counts in `memcache_timeouts`,
  and is left alone for a while after a few errors, also when many keys are
  looked up.
