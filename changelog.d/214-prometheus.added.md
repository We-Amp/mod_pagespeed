- **The module's statistics are available as Prometheus metrics.** Add
  `?format=prometheus` to a statistics page (`StatisticsPath`,
  `GlobalStatisticsPath`, or the `statistics` page below an admin path) on
  nginx, Apache, IIS or Envoy. The answer is a fixed, documented set of
  counters and histograms named `pagespeed_module_*`: rewrites, bytes
  delivered, cache lookups, fetches, HTML cache and page timings. The access
  rules are those of the page itself, and there is nothing to switch on.
