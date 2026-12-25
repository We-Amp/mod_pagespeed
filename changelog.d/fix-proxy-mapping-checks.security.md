- **The module follows the server's access rules more strictly.** With
  `MapProxyDomain`, a visitor could reach files on the mapped server that an
  access rule or the mapped directory leaves out, and a visitor or the mapped
  server could influence the answer that other visitors get. A `MapOriginDomain`
  to a directory of the origin could also give access to files outside that
  directory. Also without `MapProxyDomain`, an access rule was not
  applied in every case to `.pagespeed.` addresses on nginx and Apache, and to
  the admin pages on nginx.
  A mapped server now only gets the headers of a visitor that it needs to choose
  a file or a version of it, such as `Accept`, `User-Agent`, `Range` and
  `If-None-Match`. It no longer gets `Referer`, so a mapped server that only
  serves files with a `Referer` of your site has to allow this server in another
  way. Redirects of a mapped server are no longer stored. Affected: 2.13.0 and
  earlier. Update recommended.
