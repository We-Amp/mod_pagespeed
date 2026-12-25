- **nginx: a file from a mapped server keeps all its `Cache-Control` rules.**
  When a server named in `MapProxyDomain` sent `Cache-Control` in more than one
  line, only the last line was passed on. A `private` or `no-store` could then
  be missing for a CDN or another cache in front of the server. The module's own
  cache followed all lines. Apache and IIS are not affected. Affected: 2.13.0
  and earlier. Update recommended.
