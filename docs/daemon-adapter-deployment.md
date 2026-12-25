# Running the module with the optimizer worker

This guide is on modpagespeed.com:

- [Use the optimizer worker with Apache](https://modpagespeed.com/docs/optimizer-worker-apache/): settings, cache size, start order, limits
- [Use the optimizer worker with nginx](https://modpagespeed.com/docs/installation-module/#using-the-optimizer-daemon-with-nginx): settings, start order, checks
- [Install on IIS](https://modpagespeed.com/docs/install-iis/): the optimizer service

## A web server under another unit name

At boot the optimizer service starts before `apache2.service`, `httpd.service`
and `nginx.service`. A web server under another unit name needs a drop-in, for
example `/etc/systemd/system/<your unit>.service.d/pagespeed-optimizer.conf`:

```ini
[Unit]
After=pagespeed-optimizer.service
```

Then run `sudo systemctl daemon-reload`. This sets the order only: the web
server still starts when the optimizer is absent.

## Behind a shared cache or CDN

See [CDN integration](https://modpagespeed.com/docs/cdn-integration/). The recipes for nginx and Varnish are in
[Cache one copy per device class](https://modpagespeed.com/docs/cdn-integration/#cache-per-device-class).
