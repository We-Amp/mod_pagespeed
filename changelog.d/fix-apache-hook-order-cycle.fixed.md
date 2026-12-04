- **Apache configuration tests no longer hang on some cPanel/EA4 module sets.**
  With some combinations of Apache modules, as cPanel/EA4 installs them,
  `httpd -t` and the configuration rebuild run by the package install could
  hang with mod_pagespeed loaded. They now finish as before.
