- **URLs are now parsed with a parser that follows the WHATWG URL Standard,
  by default.** URLs on internationalized domain names are handled in their
  punycode form, and a configured domain or domain mapping written in Unicode
  is converted to that form. A `Domain` entry written in Unicode that cannot
  be converted is now ignored, with a warning in the log ("... cannot be
  read as an internationalized domain name; it is ignored"); a domain
  mapping that cannot be converted is still refused ("Cannot map ...: not a
  valid domain"). An `Allow` or `Disallow` URL pattern with a Unicode host
  that gets no punycode form matches only the Unicode spelling of a host, and
  is reported with a warning; write it as `scheme://host` to match both.
  Check the log after upgrading. A few rare URL spellings, for example `%2E` or `|`
  inside a path segment, are handled differently. Builds from source can
  select the previous parser with `--//pagespeed/kernel/http:url_backend=gurl`
  for now; that option will be removed in a later release.
