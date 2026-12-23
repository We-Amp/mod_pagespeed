- **More responsive images are optimized.** The images in the `srcset` of an
  `<img>` that has no `src` are now recompressed, where before only their cache
  lifetime was extended. When an `<img>` has both `srcset` and `data-srcset`,
  as lazy loading scripts write it, both lists are optimized instead of only
  the first, so pages can now have `.pagespeed.` addresses in `data-srcset` too.
  Images in these lists are never resized. A `data-srcset` that is not a valid
  list, such as JSON or a URL template, is left exactly as written; a `srcset`
  without `src` that is not valid still gets the longer cache lifetime.
- **The `<source>` elements of a `<picture>` are optimized.** The images in their
  `srcset` are recompressed and cached longer. A source with a `type` keeps that
  type: one that says `image/jpeg` is never given a WebP. To leave a picture
  alone, put `data-pagespeed-no-transform` on the `<picture>`, or on its `<img>`
  or a single `<source>`. After the upgrade the server does extra image work
  until these images are in the cache.
- At most 256 image addresses per page are optimized in the lists that are new
  in this release: the `srcset` of an `<img>` without `src`, a `data-srcset`
  without `src` or next to a `srcset`, and the sources of a `<picture>`. Every
  address in these lists counts, also one that is there twice or cannot be
  optimized. Ordinary images do not count: not the `src` of an `<img>`, and not
  the `srcset` next to it. A list that no longer fits is skipped as a whole, and
  a shorter one after it can still fit. Nothing breaks: the skipped images keep
  their original addresses, except that those of a `srcset` without `src` still
  get the longer cache lifetime.
- New option `RewriteDataSrcset` (on by default). Turn it off to leave every
  `data-srcset` exactly as written.
- New option `RewritePictureSources` (on by default). Turn it off to leave the
  `<source>` elements of a `<picture>` exactly as written.
- As before, a preload of such an image in a `Link` response header is not
  changed, so a browser can fetch the original as well as the optimized image.
