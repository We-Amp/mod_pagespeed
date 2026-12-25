# Installing PageSpeed for IIS

This guide is on modpagespeed.com:

- [Install on IIS](https://modpagespeed.com/docs/install-iis/): installer, optimizer service, updates
- [IIS configuration](https://modpagespeed.com/docs/iis-configuration/): pagespeed.config, admin pages behind a proxy, output caching, threads

`TreatProxiedRequestsAsLocal on` serves the admin, statistics, console and
message pages to requests that a proxy on the server relays. Do not turn it on
together with a module that takes the client address from a forwarding header:
the pages could then be open to other visitors too.
