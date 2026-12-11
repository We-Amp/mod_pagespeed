- **The nginx we bundle is updated to 1.30.9**, which fixes seven security
  issues in nginx (CVE-2026-132779, CVE-2026-137663, CVE-2026-141128,
  CVE-2026-141132, CVE-2026-141133, CVE-2026-141135, CVE-2026-141138). This
  covers the native nginx + optimizer packages and the
  `nginx-module-pagespeed-nginxorg` packages; the portable `ngx_pagespeed`
  module tarballs are built against nginx 1.30.9. The per-distribution
  `nginx-module-pagespeed` packages use the distribution's own nginx; apply
  your distribution's nginx security updates. **Update recommended.**
