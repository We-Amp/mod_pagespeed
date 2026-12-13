- **Resized images stay sharp on high-density screens.** `resize_images`
  now keeps up to twice the displayed width and height of an image, never
  more than the original has, instead of exactly the displayed size, which
  looked blurry on most phones and laptops. Where the original is between
  one and two times the displayed size, it is no longer resized, only
  recompressed. The page layout does not change. Images that already offer
  their own candidates are left to them: the `src` of an image whose
  `srcset` lists widths, or that has a `sizes` attribute, is no longer
  resized; with a density `srcset` (`2x`), or with `responsive_images`, the
  `src` stays at the displayed size. Visitors on standard-density screens
  download somewhat larger images, and some small images may become too
  large to inline. The new `ImageResizeTargetDensityPercent` option (100 to
  300, default 200) sets the target; `ImageResizeTargetDensityPercent 100`
  restores the previous sizing exactly. Resized image URLs change, so their
  cached copies are rebuilt once after the update.
