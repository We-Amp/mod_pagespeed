- **Path rules for the HTML cache: `DaemonHtmlCachePolicy <pattern> off`.**
  A rule keeps the pages whose path matches the pattern out of the HTML cache:
  they are neither looked up nor stored, in every mode, and a page stored for
  such a path earlier is removed at the next plain request for it. A pattern
  starts with `/` or is `*`, where `*` matches any run of characters; it is
  matched against the path without its query string, ignoring ASCII case, and
  the first matching rule decides. While any rule is set, a path with an
  encoded byte, a dot segment or an empty segment is neither looked up nor
  stored. The directive is accepted for the server and virtual hosts only; a
  virtual host that sets any rule replaces the rules it would inherit, and the
  server warns at startup when inherited `off` rules are dropped that way. A
  refused rule line is logged with its reason and keeps that configuration
  report-only until it is corrected (serving gap `policy_rule_refused`). Apache
  sets the note `pagespeed-html-cache-rule` and nginx the variable
  `$pagespeed_html_cache_rule` to the rule that matched; with optimizer C API
  1.19 or later the decision log names it too. New counters:
  `daemon_html_refused_rule_off`, `daemon_html_refused_rule_noncanonical`,
  `daemon_html_fallthrough_rule_off`,
  `daemon_html_fallthrough_rule_noncanonical` and
  `daemon_html_removed_rule_off`. The diagnostics bundle replaces the rules'
  values. See `docs/html-cache-serve-variants.md`.
