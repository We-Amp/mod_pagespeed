- **The inline preview of an image uses the image conversion limits.** The
  preview applies `AvifTimeoutMs`, `WebpTimeoutMs` and
  `ImageMaxAnimatedFrames` like the image itself, and is never an animated
  AVIF.
