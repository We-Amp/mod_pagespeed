- **URLs are now parsed with a parser that follows the WHATWG URL Standard,
  by default.** URLs on internationalized domain names are handled in their
  punycode form, and a configured domain written in Unicode is converted to
  that form. A `Domain` or domain-mapping entry written in Unicode that cannot
  be converted is now ignored and logged as a warning in the server's error
  log ("... cannot be read as an internationalized domain name; it is
  ignored", or "Cannot map ...: not a valid domain"), so check the log after
  upgrading. A few rare URL spellings, for example `%2E` or `|` inside a path
  segment, are handled differently. Builds from source can select the
  previous parser with `--//pagespeed/kernel/http:url_backend=gurl` for now;
  that option will be removed in a later release.
