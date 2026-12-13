- **Compressed responses that end early are no longer cached as complete.** A
  gzip or deflate response from the origin that stops before the end of its
  compressed data, or without its gzip trailer, is no longer cached or
  optimized as if it were whole; it is passed through unchanged. A gzip
  response made of several concatenated members is passed through unoptimized
  too, instead of being cut to its first member.
