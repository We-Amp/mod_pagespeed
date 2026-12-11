- **Fixed shared-cache issues that could let a shared cache serve an
  optimized image or stylesheet made for one client to other clients.** An
  update is recommended. Sites behind a CDN or other shared cache should
  purge cached `.pagespeed.ic.` and `.pagespeed.cf.` URLs after upgrading.
