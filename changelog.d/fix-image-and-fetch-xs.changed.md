- **WebP conversion has a 5 second timeout by default.** `WebpTimeoutMs`
  defaults to 5000 instead of no timeout, as `AvifTimeoutMs` already does. An
  image whose conversion takes longer is served in its own format.
