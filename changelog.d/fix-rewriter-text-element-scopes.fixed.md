- **Filters leave the content of `<noscript>`, `<noembed>` and `<noframes>`
  in place.** Browsers read that content as text (`<noscript>` when scripts
  are enabled). `combine_heads` no longer merges a `<head>` found there into
  the page head, `move_css_to_head` and `move_css_above_scripts` no longer
  move a `<style>` or stylesheet link out of a `<noembed>` or `<noframes>`
  (nor use a `</head>` or `<script>` inside one of the three as the place to
  move styles to), and `combine_css` and `combine_javascript` treat a
  stylesheet or script inside a `<noembed>` or `<noframes>` as a barrier, as
  they already did for `<noscript>`. Meta tags, resource URLs and inlined
  images inside a `<noembed>` or `<noframes>` likewise no longer set response
  headers (`convert_meta_tags`), feed DNS prefetch or preload hints, or serve
  as the source for deduplicated images. A page whose first lazy-loaded
  image sits inside a `<noembed>` or `<noframes>` no longer leaves its other
  images unloaded: `lazyload_images`, `inline_preview_images` and
  `defer_iframe` leave images and iframes there as they are and add their
  scripts outside, and `prioritize_critical_css` and its beacon skip
  stylesheets there, as they did for `<noscript>`. The critical images beacon,
  `prioritize_critical_images` and the redirect added when a page exceeds the
  HTML size limit likewise leave the content of all three elements alone, so
  critical image data is collected when the page's first image sits inside a
  `<noembed>` or `<noframes>`.
