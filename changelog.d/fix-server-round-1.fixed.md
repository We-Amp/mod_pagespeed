- **Apache: compressed CSS and JavaScript from a proxied application are optimized
  in place.** With `ProxyPass` and `mod_deflate` together, a file whose headers
  arrived ahead of its body was never optimized when a browser asked for it by its
  own address, and the log hardly showed it. Files on disk and nginx were not
  affected.
- nginx: when the origin of a `MapProxyDomain` file breaks off early, the visitor
  gets the headers and the part that arrived, and then the end of the connection,
  as with `proxy_pass`. Before, a short beginning was dropped and the connection
  closed without any answer.
- Apache and IIS count a page whose `Content-Encoding` the module cannot read in
  `daemon_html_refused_encoding`, as nginx does.
- **IIS: Event Viewer shows the module's entries without "The description for
  Event ID 1000 … cannot be found".** The installer now registers the event
  source `PageSpeed`.
- **IIS: the page that says why the module is not running calls it
  mod_pagespeed.** It still used the name IISpeed.
