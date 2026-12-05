- Apache: with `ModPagespeed off`, a request's `PageSpeed=on` no longer
  turns the module on. Sites that relied on this should use
  `ModPagespeed standby`.
- Envoy: on a virtual host with `enabled: false`, a request's
  `PageSpeed=on` no longer turns the module on. Sites that relied on this
  should use `custom_options: { EnableRewriting: "standby" }` instead.
- IIS: with `pagespeed off`, a request's `PageSpeed=on` no longer turns the
  module on. Sites that relied on this should use
  `pagespeed EnableRewriting standby`.
- Apache and IIS: where the configuration turns the module off, an
  application's own `PageSpeed: on` response header no longer turns it on,
  as on nginx. Use standby there too.
