- **HTTPS resources are fetched on Enterprise Linux without `SslCertFile`.** With neither `SslCertFile` nor
  `SslCertDirectory` set, the module looked for the system's CA certificates only where Debian and Ubuntu keep
  them. On AlmaLinux, Rocky Linux and RHEL every HTTPS fetch then failed, so resources that the module fetches
  over HTTPS were not optimized. This concerned the nginx packages, and Apache with a `pagespeed.conf` that does
  not name the certificates. Now the module uses the first file it can read from the usual places. A value you
  set yourself still wins, and certificates are verified as before. If there is no such file, the error log says
  so and names `SslCertFile`.
