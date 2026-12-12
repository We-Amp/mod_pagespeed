- **Sticky option cookies keep values that were sent percent-encoded.** An
  option set through the query string with an encoded character, such as
  `PageSpeedFilters=rewrite_css%2Ccombine_css` as browsers and forms send it,
  applied to that request but was dropped on every later request that carried
  only the cookie. The cookie now applies the same options as the query string
  it came from.
