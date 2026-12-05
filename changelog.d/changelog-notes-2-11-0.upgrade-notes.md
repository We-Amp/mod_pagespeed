- **Restart fully after upgrading to get the lower disk write load.** After
  upgrading, stop the web server and the pagespeed-optimizer service, then
  start the optimizer and then the web server. A graceful reload is not
  enough. No cache action is needed on upgrade. For the lower disk write load
  to take full effect, clear the operating system's page cache or reboot after
  the restart.
