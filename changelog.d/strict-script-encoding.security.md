- **Cross-site scripting in scripts that the module adds to a page is fixed.**
  Under certain conditions, a visitor could be made to run a script in their
  browser on the site's own address. The default filters are affected. Severity:
  medium. Affected: 2.13.0 and earlier. Update recommended. Combined JavaScript
  files get a new address once after the update, so browsers download them
  again. The text of some scripts that the module adds to a page differs from
  before: a site that lists such a script by hash in its
  Content-Security-Policy has to compute the hash again.
