- **`Cache-Control: no-transform` is honored again with the optimizer.** Since
  2.7.0 a stylesheet, script or image whose origin sends `no-transform` was
  optimized anyway after its first serve from the optimizer's cache. Such a file
  is now sent as the origin wrote it, also when an optimized copy was stored
  before the origin added the directive. With `DisableRewriteOnNoTransform off`
  it is still optimized.
