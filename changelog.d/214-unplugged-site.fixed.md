- Sites with PageSpeed `unplugged` are served normally. In 2.13.0 and earlier
  this did not work on IIS. In 2.13.0 it also did not work on Apache and nginx
  with the HTML cache (`DaemonHtmlCache`) on; on nginx, `pagespeed off` was
  affected in the same way. If you use one of these combinations, we recommend
  updating. Until then, `off` instead of `unplugged` works on IIS and Apache,
  and `pagespeed standby;` works on nginx.
