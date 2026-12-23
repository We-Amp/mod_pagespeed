- **Module scripts, web fonts and `crossorigin` files of a page's own site are
  served optimized with the optimizer.** Chrome and other Chromium browsers send
  an `Origin` header with `<script type="module">`, its imports, web fonts, and
  scripts, stylesheets and images with a `crossorigin` attribute, also when the
  file is on the site itself. Since 2.10.0 every such request was left to the web
  server. Now it is answered from the optimizer's cache when the browser says
  that the request is to the page's own origin (`Sec-Fetch-Site: same-origin`)
  and `Origin` equals the scheme, host and port of the request. Requests from
  other origins still go to the web server, so its CORS headers keep working.
  - Browsers send `Sec-Fetch-Site` only to HTTPS sites and localhost. Behind a
    proxy that ends TLS, `RespectXForwardedProto` has to be on.
  - These answers carry `Vary: Origin`. A CDN that ignores `Vary` can store an
    answer without `Access-Control-Allow-Origin` and give it to another site.
    That could already happen with any request without `Origin`; it can now
    happen more often. If other sites use your fonts or scripts through such a
    CDN, send `Access-Control-Allow-Origin` with every response for those files,
    not only when the request has an `Origin`.
