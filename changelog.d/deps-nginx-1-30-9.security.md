- **The nginx we bundle is updated to 1.30.9, nginx's security release of
  2026-12-09, which with 1.30.8 (2026-11-23) fixes seven security issues in
  nginx: memory-safety issues (among them in HTTP/3, TLS 1.3 keepalive
  connections, request body handling and the mp4 module), a memory
  disclosure, a header-handling buffer overflow when proxying to FastCGI, SCGI
  or uwsgi, and an excessive-CPU issue with TLS early data (CVE-2026-132779,
  CVE-2026-137663, CVE-2026-141128, CVE-2026-141132, CVE-2026-141133,
  CVE-2026-141135, CVE-2026-141138).** This covers the sidecar native pair and
  the `nginx-module-pagespeed-nginxorg` packages; the portable
  `ngx_pagespeed` module tarballs are built against nginx 1.30.9.
  **Update recommended.** The per-distribution `nginx-module-pagespeed`
  packages build against the distribution's own nginx, which the
  distribution's security updates cover.
