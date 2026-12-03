- **Apache: pages a front controller's rewrite answers are stored and served
  from the HTML cache (experimental).** A request that a `RewriteRule` in `.htaccess` or a
  `<Directory>` block sends to a local script, such as the stock WordPress
  rules, is stored and served under the URL the client asked for. The page is
  bound to the handler, file, path info and query the redirected request ran,
  and is answered only after that request's own access, authentication and
  authorization checks ran; a user the server authenticated on any pass of
  the request counts as a credential. A rule that sends some visitors to
  another script never hands them the other script's page. Requests that go
  through more than one internal redirect, an `ErrorDocument`, or a redirect
  another handler made (an `Action` handler, a CGI script's local
  `Location`) are never stored or served. Each is counted in
  `daemon_html_internal_refused` once, when its response would otherwise be
  stored, with the cause in the decision log; a HEAD, a 304, a response that
  is not a 200 HTML page and a subrequest are refused but not counted. An unsafe request (`POST`, `PUT`, `DELETE`, ...) that ends
  in an internal redirect invalidates the client's URL once, with the
  client's method, also where the server rewrote the method of the
  redirected request. With `mod_expires` loaded, a page whose script sends
  its own `Cache-Control` gets a second one from `mod_expires` and is not
  stored; a script that sends none gets its lifetime from `mod_expires`.
