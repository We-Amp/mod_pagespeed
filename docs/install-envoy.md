# Installing PageSpeed for Envoy

**Status: Experimental**

The Envoy port is experimental and must not be exposed to untrusted networks.

> **Experimental. Not for production.** The Envoy port is built from source
> only, has no packaged release, and is not covered by the release security
> statements. Its administrative paths answer every client unless `admin_auth`
> is enabled. Run it only on a trusted network, behind authentication, and
> expect no support or security commitment.

## Availability

The Envoy HTTP filter is **experimental** and **not packaged for external
install** — no pre-built artifact is published (no apt/dnf package, container
image, or download). It can be built from the public mod_pagespeed
source tree (see `DEVELOPER.md`). CI builds the filter and runs its unit tests every night; the Envoy system tests below do not run in CI. **Contact us** for setup guidance.

The reference below documents how the filter is configured once a build is in
place.

## Configuration

See `pagespeed-envoy.yaml` in the repository root for a complete example.

Key configuration sections:
- PageSpeed filter configuration
- Admin authentication (token, IP allowlist, rate limiting)
- Redis cache backend
- Circuit breaker for resource fetching
- Prometheus metrics at `/stats/prometheus`
- Health endpoint at `/pagespeed/health`

### Minimal configuration snippet

```yaml
http_filters:
  - name: pagespeed
    typed_config:
      "@type": type.googleapis.com/pagespeed.Decoder
      # Required legacy fields: any non-empty value.
      key: "placeholder"
      val: "placeholder"
      file_cache_path: "/var/cache/pagespeed/files/"
      log_dir: "/var/log/pagespeed/"
      virtual_hosts:
        - host_pattern: "*"
          options:
            rewrite_level: "CoreFilters"
            enabled_filters: "combine_css,combine_javascript,rewrite_images"
  - name: envoy.filters.http.router
    typed_config:
      "@type": type.googleapis.com/envoy.extensions.filters.http.router.v3.Router
```

The options are the fields of the `pagespeed.Decoder` message in `pagespeed/envoy/http_filter.proto`; other PageSpeed directives go in a virtual host's `custom_options` map.

### Path normalization

In-place resource optimization looks up and records a resource only when the
request path and query are already in their canonical form: no dot segments,
no backslashes, no fragment and no bytes that need escaping. Any other spelling is
passed upstream untouched and never cached. Set `normalize_path` on the
`HttpConnectionManager`, as `pagespeed-envoy.yaml` does, so that Envoy routes
and forwards the normalized path and such requests are optimized too:

```yaml
normalize_path: true
```

Two related settings are optional. They do not let more requests be
optimized, and both change the path the upstream receives:

- `merge_slashes: true` merges runs of slashes before routing and
  forwarding.
- `path_with_escaped_slashes_action` decides what happens to `%2F` and
  `%5C` in a path. `UNESCAPE_AND_REDIRECT` redirects every such request to
  the unescaped path, which breaks APIs that use escaped slashes and is
  refused for gRPC; `KEEP_UNCHANGED` forwards them as sent.

### HTML caching

Rewritten HTML is served as not cacheable by shared caches by default. The
rewriter adds `Vary: Accept, Save-Data, User-Agent` (the headers its image
URLs and inlining depend on; fewer when fewer image filters are on) to the
response headers it produces, for GET and HEAD. If you let a CDN or
proxy store the HTML (for example with `ModifyCachingHeaders off`), see "Behind
a shared cache or CDN" in
[daemon-adapter-deployment.md](daemon-adapter-deployment.md), including how to
make the HTML the same for every client with `ImagePreserveURLs on`.

## Verification

```bash
curl -I http://localhost:8080/
# Should show an X-PageSpeed: <version> response header
```

## Key Metrics

- `pagespeed.html_rewrites_total` -- Total HTML pages rewritten
- `pagespeed.ipro_cache_hits` -- IPRO cache hit count
- `pagespeed.rewrite_latency_ms` -- Rewrite processing time

## System Tests

```bash
./test/system/run_envoy_tests.sh
./test/system/run_envoy_tests.sh -k sanity  # Quick check
```

The Envoy system tests do not run in CI, so no current pass and skip counts are published; the expected skips are listed in [envoy-limitations.md](envoy-limitations.md).

## Known Limitations

See [envoy-limitations.md](envoy-limitations.md) for full details.

Key differences from Apache:
- Filters that learn from browser reports (critical CSS, image priorities, rendered image sizes, load-time statistics) do nothing, because Envoy has no handler for those reports
- IPRO cache lifetime differs (upstream max-age minus cache time)
- Outbound HTTPS uses system CA store via BoringSSL/libcurl, not Envoy's TLS config
