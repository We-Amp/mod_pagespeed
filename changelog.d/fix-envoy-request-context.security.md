- Envoy: a remote client could make the server send requests to other hosts.
  Affected: 2.13.0 and earlier. Update recommended for Envoy sites. On a
  listener without an IP address, such as a Unix socket, the module now fetches
  a site's own files from 127.0.0.1, port 80 or 443. If the site isn't served
  there, set an origin mapping; without one, pages are served unchanged.
