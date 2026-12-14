- **A default lifetime per path for the HTML cache: `default-max-age=`.** A
  `DaemonHtmlCachePolicy` rule can now set `default-max-age=N` (0 to 86400
  seconds), the lifetime for pages on its paths whose origin sent no caching
  header at all, in place of `DaemonHtmlCacheAgentDefaultMaxAge` there
  (`/docs/* default-max-age=600`). It applies under the same conditions as
  that setting: a serving mode, an anonymous request, and no `Cache-Control`,
  `Expires`, `Set-Cookie` or other caching header from the origin or the
  server configuration; `DaemonHtmlCacheMaxAge` caps it. Such pages are
  answered to agents only, unless the rule itself also says `scope=all`; they
  get no automatic grace. `default-max-age=0` gives the paths no default
  lifetime but does not turn caching off (use `off` for that). Changing the
  value leaves only the pages stored with it unanswered until they are stored
  again. New counters `daemon_html_would_store_rule_fill` and
  `daemon_html_grace_vetoed_rule_fill`. `pagespeed-doctor` checks the key
  and `pagespeed-doctor --html-cache-path` shows the default lifetime a path
  gets. On IIS a `ModPagespeedDaemonHtmlCachePolicy:` line, read as a match
  line, is now refused like the plain form, and `pagespeed-doctor` no longer
  reports a rule inside an Apache `<Macro>` as refused. In
  `serve-cached-html`, `daemon_html_fallthrough_<reason>` now also counts the
  optimizer library's reasons for not answering a lookup of the stored page
  from the cache, Markdown requests that fall back to the page included (for
  example `absent`, `stale`, `cookie_request`), and `other` for a reason
  with no counter of its own. See
  `docs/html-cache-serve-variants.md`.
