- Apache: on a site that refuses or answers as not found requests for
  files that are not on disk before mod_pagespeed handles them, and that
  has a local `ErrorDocument` for that status, URLs of optimized resources
  (names containing `.pagespeed.`) and the module's own paths under those
  locations now get the error page instead of the optimized resource. To
  check, look for rules that return 403 or 404 for paths missing on disk,
  such as `RewriteCond %{REQUEST_FILENAME} !-f` with `[R=404]` or `[F]`, in
  places that also set a local `ErrorDocument`, and request a page's
  optimized resources after the upgrade. To fix, exempt those URLs from the
  rule, for example with `RewriteCond %{REQUEST_URI} !\.pagespeed\.`.
