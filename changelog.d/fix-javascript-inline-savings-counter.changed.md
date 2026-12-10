- **Inline scripts no longer inflate the JavaScript savings statistics.**
  `javascript_total_bytes_saved` and `javascript_total_original_bytes` are
  meant to grow once per script, when it is optimized. They also counted every
  inline `<script>` again on each page view, so on a site with inline scripts
  they kept growing with traffic and could dwarf the image and CSS figures.
  Inline scripts are now counted in two statistics of their own,
  `javascript_inline_total_bytes_saved` and
  `javascript_inline_total_original_bytes`, which grow per page view. The two
  original statistics now cover script files only and will read lower than
  before on such sites; dashboards or alerts built on them may need a new
  baseline.
