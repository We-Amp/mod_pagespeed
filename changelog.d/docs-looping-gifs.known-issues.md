- **Animated GIFs that play for ever stop after one play when the module itself
  converts them to WebP.** This happens only with `convert_to_webp_animated` on,
  which is not the default; `RewriteLevel AllFilters` also turns it on. This is
  not new in this release. Workaround: turn that filter off with
  `DisableFilters convert_to_webp_animated`, in the same place where it was
  turned on.
