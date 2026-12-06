- **URLs are now parsed with a WHATWG URL Standard parser by default.** The
  module reads URLs the way current browsers do. URLs on internationalized
  domain names are handled in their punycode form, and a configured domain
  written in Unicode is converted to that form. Builds from source can select
  the previous parser with `--//pagespeed/kernel/http:url_backend=gurl` for
  now; that option will be removed in a later release.
