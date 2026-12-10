- **Latency and size histograms resolve small values.** The cache latency
  and size histograms (`*_hit_latency_us`, `*_insert_latency_us`,
  `*_insert_size_bytes`, `*_lookup_size_bytes`), the HTML rewrite time
  histogram and the fetch latency histogram used evenly wide buckets: 2,000 µs
  wide for cache latencies, 10,000 bytes wide for sizes. Values that are
  mostly far smaller than one bucket all landed in the first bucket, so the
  median and percentiles said little: for example, lookups that all take a few
  tens of microseconds showed a median near the middle of that first bucket.
  These histograms now use buckets one unit wide below 100 and two significant
  digits wide above (100 to 110, 1,000 to 1,100, and so on), so an estimate is
  within a tenth of the values it stands for. Their ranges grow to 10 seconds
  for latencies and 100 MB for sizes. The bucket bounds in the histograms JSON
  (`start`, `limit`) change accordingly; the fields themselves do not.
