- **Path rules for the HTML cache: `DaemonHtmlCachePolicy <pattern> <keys>`.**
  `off` keeps the pages whose path matches the pattern out of the HTML cache:
  they are neither looked up nor stored, in every mode, and a page stored for
  such a path earlier is removed at the next plain request for it.
  `scope=agents` or `scope=all` sets who is answered with the stored page on
  those paths, in place of `DaemonHtmlCacheServeScope`, and `grace=N` (0 to
  86400 seconds) sets their grace window, in place of `DaemonHtmlCacheGrace`;
  join several keys with commas (`scope=all,grace=600`). A rule that opens an
  agents-only virtual host's paths to every visitor does not take that host's
  explicit grace, and turns `DaemonHtmlCacheAgentDefaultMaxAge` off there. On
  a path holding `;` or `\` only `off` applies (counter
  `daemon_html_rule_positive_ignored`). A pattern starts with `/` or is `*`,
  where `*` matches any run of characters; it is matched against the path
  without its query string, ignoring ASCII case, and the first matching rule
  decides. While any rule is set, a path with an encoded byte, a dot segment or
  an empty segment is neither looked up nor stored. The directive is accepted
  for the server and virtual hosts only (on Apache, not inside
  `<ModPagespeedIf>`); a virtual host that sets any rule replaces the rules it
  would inherit, and the server warns at startup when inherited `off` rules
  are dropped that way. A refused rule line is logged with its reason and
  keeps that configuration report-only until it is corrected (serving gap
  `policy_rule_refused`); on IIS this includes a line that names the directive
  but is not read as it, such as an indented one. Apache sets the note
  `pagespeed-html-cache-rule` and nginx the variable
  `$pagespeed_html_cache_rule` to the rule that matched; with optimizer C API
  1.19 or later the decision log names it too. New counters:
  `daemon_html_refused_rule_off`, `daemon_html_refused_rule_noncanonical`,
  `daemon_html_fallthrough_rule_off`,
  `daemon_html_fallthrough_rule_noncanonical`,
  `daemon_html_removed_rule_off` and `daemon_html_rule_positive_ignored`. The
  diagnostics bundle replaces the rules' values. `pagespeed-doctor` checks the
  rules of each virtual host (check D16), and `pagespeed-doctor
  --html-cache-path <path>` shows which rule decides a path and the scope and
  grace it gets. See `docs/html-cache-serve-variants.md`.
