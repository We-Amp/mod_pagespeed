- **Every page in the HTML cache is bound to the target the server ran.**
  With a C API 1.15 library, each stored page records, beside the
  credentialed policy, the target its request ran: on Apache the handler,
  file, path info and query, read once at the module handler's entry; on
  IIS the URL the request executes after URL Rewrite. A page, and its
  Markdown copy, are only ever served to a request the server sends to the
  same target, and only after the server's access rules for that target
  ran. A rewrite rule that sends some visitors elsewhere (by cookie, header,
  user agent or address) never hands them the other target's page; a rule
  that changes the answer without changing the target, such as an
  environment variable a script reads, is not covered and stays with the
  pages that personalise without `Vary`. The cache keys and every request
  check read the client's own request and method, also where the server
  rewrites the method of an internal redirect. Subrequests and internal
  redirects a port does not vouch for are never looked up or stored, and are
  counted in `daemon_html_internal_refused` with the cause in the decision
  log; an unsafe request among them still invalidates the client's URL. New
  counters report pages stored and served for rewritten requests
  (`daemon_html_internal_stored`, `daemon_html_internal_served_html`,
  `daemon_markdown_internal_served`) and stores that replaced a page
  recorded for another target or under other settings
  (`daemon_html_restored_stamp_mismatch`).
