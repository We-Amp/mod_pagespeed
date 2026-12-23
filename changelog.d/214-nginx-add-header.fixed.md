- **nginx with the optimizer worker: a site that uses `add_header` gets its
  images, stylesheets and scripts optimized in place.** One such header, HSTS
  most often, used to switch that off for every file it was added to. nginx adds
  the header to the optimized answer too, with the value of the location that
  serves it. A header that the origin itself sends still keeps a file on the
  ordinary path; the log names it.
- **nginx with the optimizer worker: `add_header Cache-Control` and `add_header
  Vary` no longer lead to a second line** on files served from the worker's
  cache.
