- **Images saved in a wider colour space lose some colour.** This affects photos
  and other images in JPEG or PNG that use Display P3, as recent phones save
  them, or Adobe RGB, as many cameras can save them. The optimized image no
  longer has the colour profile, so browsers show its colours less saturated.
  This is not new in this release. JPEG photos in CMYK, the format for print,
  that carry a colour profile are affected too: in some browsers their colours
  are then clearly wrong. Two workarounds, tested on nginx and Apache, with and
  without the optimizer worker:
  - For JPEG and PNG: exclude those images with a `Disallow` line whose pattern
    matches your files, for example `pagespeed Disallow "*/photos/*";` on nginx
    or `ModPagespeedDisallow "*/photos/*"` on Apache. They are then served as
    they are, without optimization. This also works for photos that come out
    turned.
  - For JPEG only: keep the profile in every JPEG image. For PNG this does not
    help, only the `Disallow` line does. On nginx:
    `pagespeed DisableFilters strip_image_color_profile,convert_jpeg_to_webp;`
    and on Apache:
    `ModPagespeedDisableFilters strip_image_color_profile,convert_jpeg_to_webp`.
    If you enabled `convert_jpeg_to_avif`, take that out as well. With the
    optimizer worker, also add `pagespeed InPlaceResourceOptimization off;` or
    `ModPagespeedInPlaceResourceOptimization off`. The cost: JPEG images are no
    longer converted to WebP or AVIF, so most browsers get larger files, and
    with in-place optimization off, files requested at their original address
    are not optimized.
