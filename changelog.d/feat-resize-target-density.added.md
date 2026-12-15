- **Opt-in high-density sizes for resized images.** The new
  `ImageResizeTargetDensityPercent` option (100 to 300) sets how large
  `resize_images` makes an image relative to its displayed size. The default
  of 100 keeps today's sizes. 200 serves up to twice the displayed width and
  height, never more than the original, so images stay sharp on high-density
  screens. The cost: visitors on standard-density screens download about
  double the image bytes, and some small images become too large to inline.
  With a setting above 100, the page layout does not change. The `src` of an
  image whose `srcset` lists widths, or that has a `sizes` attribute, is not
  resized. With a density `srcset` (`2x`), or with `responsive_images`, the
  `src` stays at the displayed size. For sharp images on high-density screens,
  `responsive_images` is the better route: it adds a 1x/2x `srcset`, so each
  screen downloads only the size it needs.
