- **A `.pagespeed.` image URL whose extension does not name the format of
  the stored image is no longer answered as a long-lived public response.**
  When such a URL was requested and the image was rebuilt for the request, the
  response carried `Cache-Control: public, immutable` with a one-year
  lifetime, like the URL the page holds. It is now answered like a URL with a
  mismatched hash: `private`, with the lifetime capped at the implicit one. A
  conditional request for such a URL gets a `304` without caching headers.
  This also applies to an image URL with an extension that is not recognised,
  and to an image with an extended cache lifetime (`.pagespeed.ce.`) requested
  under the extension of another format. Pages rewritten by mod_pagespeed do
  not contain such URLs, and URLs whose extension names the format of the
  image are served as before.
