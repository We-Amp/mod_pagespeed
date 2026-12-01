- **In-place optimization and the HTML cache use only the canonical request
  path.** In-place resource optimization and the HTML cache now only store or
  serve a response when the request path is already in its canonical form, on
  every port; any other spelling of a path (a dot segment, a backslash, a
  fragment anywhere in the target, query included) is passed to the server or
  origin as before, without being optimized or cached. On Envoy, set
  `normalize_path: true` on the HTTP connection manager, as the sample
  `pagespeed-envoy.yaml` now does, so such requests are normalized and
  optimized too.
- **The Apache HTML cache no longer stores pages under escaped or non-ASCII
  paths, or under paths with runs of slashes.** A page is stored or served
  only when the path as sent is exactly the path httpd decoded it to, as on
  nginx; other pages are served by the origin as before.
- **A response the server took from another file is no longer recorded in
  place.** On nginx, when `rewrite ... break` or `try_files` answers a request
  from another file, or with another query, without an internal redirect,
  in-place resource optimization does not record that response under the
  requested URL. On Apache, a request that `mod_rewrite` rewrote (including a
  `[P]` rule in a directory), that a fixup mapped to another file or handler,
  or that was redirected internally is still looked up, but not recorded. On
  IIS, a request that a URL Rewrite rule sent to another path or query is not
  recorded. As a result, static assets that are only reachable through such a
  rewrite are no longer optimized in place; serve them under their own URL to
  keep that.
