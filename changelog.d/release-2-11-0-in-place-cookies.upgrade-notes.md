- If you run mod_pagespeed with the pagespeed-optimizer worker, upgrade the
  worker to the release of the same version: it stores everything under new
  cache keys, so resources recorded by earlier versions are fetched again. No
  purge is needed.
