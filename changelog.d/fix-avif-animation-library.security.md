- **Animated AVIF: update if `convert_to_avif_animated` is on.** With that
  filter on, 2.13.0 and earlier may be affected by CVE-2026-56208, a defect in
  the library that makes AVIF files. The filter is off by default, but
  `RewriteLevel AllFilters` turns it on too. Update recommended. Until then,
  turn it off with `ForbidFilters convert_to_avif_animated`.
