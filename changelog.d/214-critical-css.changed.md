- **Fewer round trips to memcached and Redis for each HTML page.** The records
  that the module keeps about a page (such as its critical images) are now read
  with one request to the external cache, not one after the other. Other
  lookups of several keys at once also take one round trip with Redis for up to
  16 keys (with Redis Cluster, one per server). The `pcache-cohorts-*` hit
  latency histograms now count the time until all records of the page are in.
- **Statistics renamed:** `pcache-cohorts-beacon_cohort_*` (hits, misses,
  inserts, deletes) is replaced by `pcache-cohorts-beacon_asked_css_*`,
  `pcache-cohorts-beacon_css_*`, `pcache-cohorts-beacon_asked_images_*` and
  `pcache-cohorts-beacon_images_*`. What browsers reported is now kept in these
  four records.
