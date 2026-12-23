- On IIS, a request with `Cache-Control: no-transform` gets the page as the site
  made it, as on nginx and Apache. `IgnoreClientDirectives no-transform` leaves
  the request header without effect, as before this version.
