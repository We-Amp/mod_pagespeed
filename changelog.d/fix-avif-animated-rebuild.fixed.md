- **Optimized `.avif` and `.webp` image URLs made under the animated
  conversion filters are rebuilt as they were made.** With
  `convert_to_avif_animated` (or `convert_to_webp_animated`) on, an optimized
  `.avif` (or `.webp`) URL for an animated GIF that had to be rebuilt after
  its cached copy was gone could not be produced again, and the original GIF
  was served instead until the image was optimized again for a page. The same
  happened to `.webp` URLs of still graphic PNG and GIF images that
  `convert_to_webp_animated` had converted to lossless WebP. Such URLs are now
  rebuilt the way the page rewrite makes them for a client that accepts the
  format. With an animated conversion filter on, these images are optimized
  once more after upgrading.
