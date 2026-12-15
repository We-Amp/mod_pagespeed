- **More keys for HTML cache path rules: `scope=` and `grace=`.** A
  `DaemonHtmlCachePolicy` rule can now set `scope=agents` or `scope=all`, who
  is answered with the stored page on the paths it matches, in place of
  `DaemonHtmlCacheServeScope`, and `grace=N` (0 to 86400 seconds), their grace
  window, in place of `DaemonHtmlCacheGrace`; join several keys with commas and
  no spaces (`scope=all,grace=600`). A rule that opens an agents-only virtual
  host's paths to every visitor does not take that host's explicit grace, and
  turns `DaemonHtmlCacheAgentDefaultMaxAge` off there. On a path holding `;`
  or `\` only `off` applies; a rule's other keys are ignored there (new
  counter `daemon_html_rule_positive_ignored`), so a path that must not be
  cached needs an `off` rule ending in `*`. On Apache a rule inside
  `<ModPagespeedIf>` is refused, and on IIS a line that names the directive
  but is not read as it, such as an indented one, is refused; either keeps the
  configuration report-only, as any refused rule does. `pagespeed-doctor`
  checks the rules of each virtual host in its "Module directives" check
  (D16), and
  `pagespeed-doctor --html-cache-path <path>` shows which rule decides a path
  and the scope and grace it gets. See `docs/html-cache-serve-variants.md`.
