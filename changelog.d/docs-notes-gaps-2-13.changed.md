- **Vulnerability scanners match more of the published SBOM.** In
  `pagespeed-1.1-<version>.spdx.json`, the bundled C/C++ components that have
  an NVD CPE now carry it next to their purl, so CPE-based scanners such as
  grype match those components; the rest are identified by their source
  repository and pinned version. The SBOM also lists brotli, which only the
  source-only Envoy filter build uses. The VEX file
  (`pagespeed-1.1-<version>.vex.json`) is updated to cover the new matches.
