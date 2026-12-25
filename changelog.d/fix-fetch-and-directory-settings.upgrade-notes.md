- **Apache: move four directives from `.htaccess` to the server or virtual host
  configuration.** `ModPagespeedCacheFragment`,
  `ModPagespeedDownstreamCachePurgeLocationPrefix`, `ModPagespeedProxySuffix`
  and `ModPagespeedRemoteConfigurationUrl` are now ignored in `.htaccess`, for
  security. The pages keep working, and the error log names the directive and
  the file. In `<Directory>` and `<Location>` they work as before. An
  `ExperimentSpec` in `.htaccess`, or in a remote configuration on any server,
  can no longer set them in its `options=` either.
- **`LoadFromFile`: files whose address has an escaped character are fetched
  over HTTP.** This concerns addresses such as `100%25.css` or `caf%C3%A9.css`;
  a space (`%20`) is still read from disk. These files can now be optimized, and
  the module sends requests for them to the site's own server. A file whose real
  name contains an escape, such as `a%2Bb.css`, is only found at an address
  where the web server finds it too.
- **`MapOriginDomain`: add the host header to each line that needs it.** Each
  line now keeps its own host header. Before, the last line for a server set it
  for every domain on that server. If several `MapOriginDomain` lines name the
  same server and only the last one gives a host header, add that header to each
  line that needs it.
