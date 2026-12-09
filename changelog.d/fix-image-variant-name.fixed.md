- **Optimized `.webp` and `.avif` image URLs are no longer rebuilt in the
  other format.** With an AVIF conversion filter on, an optimized image URL
  ending in `.webp` that had to be rebuilt after its cached copy was gone
  could be answered with AVIF (`Content-Type: image/avif`), which browsers
  without AVIF support show as a broken image. An `.avif` URL could likewise
  be answered with WebP. Sites that turn on
  `PubliclyCacheMismatchedHashesExperimental` and sit behind a CDN or other
  shared cache should purge cached `.pagespeed.ic.` images ending in `.webp`
  or `.avif` after upgrading.
