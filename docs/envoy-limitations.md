# Envoy PageSpeed Known Limitations

**Status: Experimental**

The Envoy port is experimental and must not be exposed to untrusted networks.

## Architecture Differences

The Envoy PageSpeed filter uses a fundamentally different architecture from the
Apache module. Key differences:

- **Non-blocking**: Envoy is event-driven. `X-PSA-Blocking-Rewrite` works
  when `blocking_rewrite_key` is set in the filter configuration.
- **Independent fetcher**: Uses `CurlUrlAsyncFetcher` linked against BoringSSL,
  not Envoy's ClusterManager. Outbound HTTPS uses the system CA store, not
  Envoy's TLS configuration.
- **Threading model**: ProxyFetch runs on worker threads; `EnvoyAsyncFetch`
  bridges to Envoy's dispatcher thread via `shared_from_this()` and atomics.

## Known Functional Limitations

### No Beacon Handler
The Envoy filter does not take in the reports that browsers send back
(beacons), so what depends on them does less here than on Apache, nginx and
IIS:

- `prioritize_critical_images`, `inline_preview_images` and
  `resize_rendered_image_dimensions` change nothing.
- `prioritize_critical_css` never learns which rules a page uses, so its
  stylesheets stay as they are.
- `lazyload_images` works, but does not know which images are above the fold.
  It leaves the first images of the page alone (`LazyloadImagesSkipFirst`).
- `add_instrumentation` adds its script, but the reports are not counted:
  they go to your origin, at `/envoy_pagespeed_beacon`. Leave it off.

### IPRO Cache Lifetime
When serving IPRO-optimized resources, Envoy returns the upstream `max-age`
minus the time the resource spent in cache, rather than the configured
`implicit_cache_ttl_ms` value.

### Connection Header
Envoy sends no `Connection: keep-alive` to HTTP/1.1 clients. Connections
persist all the same: that is the default of HTTP/1.1.

### Version String
Without a proper `bazel/get_workspace_status` script, the version header may
show placeholder values. The release builds include the git hash.

## Tests

Tests of features that Envoy does not have are marked
`@pytest.mark.not_envoy`, with the reason.

The Envoy system tests do not run in CI, so no current counts are published.

Run tests:
```bash
./test/system/run_envoy_tests.sh automatic/ -v  # All automatic tests
./test/system/run_envoy_tests.sh -k sanity      # Quick sanity check
```
