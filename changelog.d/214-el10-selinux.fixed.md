- With the Apache package on Enterprise Linux 10 and SELinux enforcing, the
  optimizer worker did not start (`Failed to bind to
  /run/pagespeed-optimizer/notify.sock` in its journal), so in-place
  optimization stayed off. The web server itself kept working. The package's
  SELinux policy now covers Enterprise Linux 10.
