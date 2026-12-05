- Pages that use defer_javascript and are held in a downstream cache, such as a
  CDN or proxy cache, must be refreshed after the upgrade: until then their
  element onload handlers do not run.
