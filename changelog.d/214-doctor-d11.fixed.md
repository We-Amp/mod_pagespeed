- `pagespeed-doctor` no longer advises giving the cache directory of the
  optimizer to the web server user. It did so when that user was not in the
  `pagespeed` group, and after that command the optimizer did not start. The
  doctor now names the missing group membership as the cause, and its command
  also reloads the web server, which the new membership needs. If you followed
  the old advice, run the new `pagespeed-doctor` as root: it recognizes the
  wrong owner and prints the command that gives the directory back to the
  optimizer. To do it by hand, run
  `chown -hR pagespeed:pagespeed /var/cache/pagespeed-optimizer/v4`, and then
  restart `pagespeed-optimizer` and the web server.
- `pagespeed-doctor` prints the repair commands for all cache directories with
  a problem, not only for the last one.
- When the cache directory of the packaged optimizer is missing,
  `pagespeed-doctor` prints the command that creates it with the right owner. It
  used to advise creating it for the web server user.
