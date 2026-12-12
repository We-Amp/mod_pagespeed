- **Latency histograms keep two significant digits over their full range.**
  The Core Web Vitals beacon histograms (`Beacon Reported LCP (ms)`,
  `Beacon Reported INP (ms)`, `Beacon Reported TTFB (ms)`,
  `Beacon Reported CLS (milli-units)`), the beacon load time histogram, the
  resource fetch, rewrite and backend first-byte latency histograms, the image
  rewrite and WebP/AVIF conversion latency histograms and
  `PropertyStoreLatencyAfterFastFinishCalledMs` used evenly wide buckets that
  ended at 5,000: every LCP or INP above 5 seconds fell into one overflow
  bucket, so the 95th and 99th percentiles of a slow site said little. They
  now use buckets one unit wide below 100 and two significant digits wide
  above, up to 1,000,000 (about 17 minutes in milliseconds, or every CLS value
  a beacon may report), so a percentile is within a tenth of the values it
  stands for. A latency that comes out negative because the clock went
  backwards is now counted in the bottom bucket instead of buckets of its own.
  The bucket bounds in the histograms JSON (`start`, `limit`) change; the
  fields do not. Histogram data resets on upgrade, as on every restart.
