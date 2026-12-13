- **Compressed responses that end early are no longer cached as complete.** A
  gzip or deflate response from the origin that stops before the end of its
  compressed data, or without its gzip trailer, is no longer cached or
  optimized as if it were whole; it is passed through unchanged. A gzip
  response made of several concatenated members is passed through unoptimized
  too, instead of being cut to its first member.
- **Corrupt or incomplete compressed responses are not retried for 5 minutes.**
  When in-place optimization cannot decompress a gzip or deflate response
  from the origin, it now remembers that for 5 minutes instead of trying to
  record the resource again, and logging a warning, on every request.
