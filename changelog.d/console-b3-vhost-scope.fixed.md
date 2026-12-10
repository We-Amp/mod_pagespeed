- **A per-host console no longer presents whole-server cache counters as
  the host's own.** On Statistics, the file, shared-memory, Cyclone and
  memcached/Redis cache families carry a "whole server" label and a note
  that they are shared by every host; the shared-memory family also says
  that a per-host console shows zeros for it, since it is counted in the
  whole-server statistics only. On Caches, the Cyclone rows for cache hits
  and misses, reads served and evictions say they are for the serving
  process. Where the web server keeps the whole-server console closed to
  visitors (a 403), the per-host console no longer links to it, and its
  URLs page no longer offers a filter for a list it cannot show.
