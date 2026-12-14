- **Compressed responses that end early are no longer cached as complete.** A
  gzip or deflate response from the origin that stops before the end of its
  compressed data, or without its gzip trailer, is no longer cached or
  optimized as if it were whole; it is passed on without being optimized. A
  gzip response made of several concatenated members is passed on
  unoptimized too, instead of being cut to its first member.
- **Responses that cannot be decompressed or recorded are not retried on
  every request.** When in-place optimization cannot record a response from
  the origin, for example a gzip or deflate body that is corrupt or ends
  early, it now remembers that for the failed-fetch retry window (5 minutes
  by default) instead of trying again, and logging a warning, on every
  request.
