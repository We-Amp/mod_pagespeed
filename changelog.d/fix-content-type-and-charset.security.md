- **The type and charset of rewritten files are handled more strictly.** In rare
  setups a rewritten file could be served in a form that a browser reads as
  something else (cross-site scripting). The default filters are affected.
  JavaScript that is not known to be UTF-8 is now minified only if browsers read
  it the same way in any charset. All caches start empty after this upgrade,
  also in memcached and Redis. Invalid characters in a stylesheet no longer add
  a line each to the server log. Affected: 2.13.0 and earlier. Update
  recommended.
