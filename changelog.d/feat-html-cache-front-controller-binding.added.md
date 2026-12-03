- **On Apache and IIS, every page in the HTML cache (experimental) is bound to the target
  the server ran.** With a C API 1.15 library, each stored page records, beside the
  credentialed policy, the target its request ran: on Apache the handler,
  file, path info and query, read once at the module handler's entry; on
  IIS the URL the request executes after URL Rewrite. A page, and its
  Markdown copy, are only ever served to a request the server sends to the
  same target. A rewrite rule that sends some visitors to another target
  never hands them that target's page; a rule that changes the answer
  without changing the target, such as an environment variable a script
  reads, is not covered and stays with the pages that personalise without
  `Vary`. On Apache the method the cache checks is the client's own. A
  request whose target cannot be bound is never looked up or stored, and on
  IIS a response whose URL another module changed after the target was read
  is never stored; both are counted in `daemon_html_internal_refused` with
  the cause in the decision log. New counters report pages stored and served for
  rewritten requests (`daemon_html_internal_stored`,
  `daemon_html_internal_served_html`, `daemon_markdown_internal_served`)
  and stores that replaced a page recorded for another target or under
  other settings (`daemon_html_restored_stamp_mismatch`).
