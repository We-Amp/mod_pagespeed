- **Vulnerability scanners match more of the published SBOM.** Every bundled
  C/C++ component in `pagespeed-1.1-<version>.spdx.json` now carries its NVD
  CPE next to its purl, so CPE-based scanners such as grype match those
  components; the few with no NVD CPE are identified by their source
  repository and pinned version. The SBOM also lists brotli, which the Envoy
  filter's source build uses. The VEX file covers the new matches that do not
  apply to the shipped versions, every VEX statement names a versioned
  package, and statements about test-only packages no longer in the source
  tree are removed.
