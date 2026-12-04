- **Restart fully after upgrading to get the lower disk write load.** After
  upgrading, stop the web server and the pagespeed-optimizer service, then
  start the optimizer and then the web server. A graceful reload is not
  enough. For the full effect on a host that ran an earlier version, also
  clear the page cache or reboot the host.
