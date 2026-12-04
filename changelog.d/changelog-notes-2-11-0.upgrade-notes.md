- **Restart fully after upgrading to get the lower disk write load.** On
  Linux, restart the `pagespeed-optimizer` service and then the web server
  (`apache2`, `httpd` or `nginx`), for example with `systemctl restart`; a
  reload or graceful restart is not enough. For the full effect on a host
  that ran an earlier version, also clear the page cache or reboot the host.
