- **Small corrections in how pages and responses are written.** In rare setups,
  text from a visitor could be read in another charset than the page's
  (cross-site scripting; Apache only), an image or stylesheet could be loaded
  that the page's author or its Content-Security-Policy did not intend, or a
  script could stay broken until its cache entry expired. Affected: 2.13.0 and
  earlier. Update recommended.
