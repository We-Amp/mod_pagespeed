- **The published VEX statements now name the SBOM's package identifiers.** Every
  package in the SBOM carries a purl, and each VEX product names exactly the
  purl of the package it is about, so `grype sbom:<sbom> --vex <vex>` on the
  release assets applies the documented suppressions.
