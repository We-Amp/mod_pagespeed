- **Fetches of optimized resources have the work limits of a page.** The images
  and imports of a stylesheet that is rebuilt for a request load four at a time,
  so the first request for a stylesheet with many images can take longer than
  before. A stylesheet that needs more work than the limits allow is served
  complete, with some or all of its images and imports as they were written.
- **At most 2 MB of large stylesheets are optimized at the same time** in one
  server process, not counting those under 100 kB. The others are served as they
  are and are optimized for a later request. The statistic
  `css_filter_large_put_off` counts them.
- **Repeated attributes of an element are left as written.** When an element has
  the same URL attribute more than once, only the first one, which is the one
  browsers use, is optimized.
- **Very long Content-Security-Policies.** A page whose policies name more than
  2000 sources in all directives together is served without optimized
  resources.
- **`inline_import_to_link` makes at most 1000 links for one page.** A `<style>`
  past that stays as written.
- **A charset of more than 64 characters is ignored,** as in browsers, in the
  headers of a page and in its meta tags.
