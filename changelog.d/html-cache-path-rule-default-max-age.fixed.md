- **IIS refuses a `ModPagespeedDaemonHtmlCachePolicy:` line.** On IIS such a
  line was read as a match line, so the rule it was meant to be was missing
  without a refusal. It is now refused, like the unprefixed
  `DaemonHtmlCachePolicy:` form.
- **`pagespeed-doctor` reads rules inside an Apache `<Macro>`.** A
  `DaemonHtmlCachePolicy` rule inside a `<Macro>` is no longer reported as
  refused.
- **Every HTML cache fall-through is counted.** In `serve-cached-html`,
  `daemon_html_fallthrough_<reason>` now also counts the optimizer library's
  reasons for not answering a lookup of the stored page from the cache,
  Markdown requests that fall back to the page included (for example
  `absent`, `stale`, `cookie_request`), and `other` for a reason with no
  counter of its own.
