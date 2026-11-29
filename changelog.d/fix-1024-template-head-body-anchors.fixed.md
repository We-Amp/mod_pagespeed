- **Filters that add content to the page's `<head>` or `<body>` no longer pick
  one inside a `<template>`.** `insert_dns_prefetch`, `insert_amp_link`, the
  noscript redirect handling (`handle_noscript_redirect` and the redirect
  `<noscript>` added for script-dependent filters) put their tags into the
  page's own `<head>` or `<body>`, not into a `<head>` or `<body>` inside a
  template (including `<template shadowrootmode>`), where they had no effect.
  An `amphtml` or canonical link inside a template no longer counts as the
  page's own. `critical_images_beacon` leaves images inside templates as they
  are and no longer inserts its script before such an image. The redirect
  added when a page exceeds the HTML size limit is placed after the template
  instead of inside it. (#1024)
