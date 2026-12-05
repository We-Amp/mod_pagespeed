- **`.pagespeed.` URLs longer than PageSpeed writes are no longer rebuilt.**
  PageSpeed never writes a rewritten URL whose path is longer than
  `MaxUrlSize` or whose last segment is longer than `MaxSegmentLength`. A
  requested URL over either limit now gets the usual not-found response, and
  the filters that turn rewritten URLs in a page back into their originals
  leave it as it is. Only the path is measured, so URLs written for a
  rewrite or shard domain are still served under a longer origin host name.
  A combined stylesheet or script that would be larger than the largest
  response the cache stores is no longer built, and the page keeps its
  separate links. In-place optimization is not affected.
