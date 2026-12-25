- **Rewritten CSS is no longer shared between sites with different host names.**
  A server that answers for unknown host names is affected without further
  settings: a visitor could change the resources that a stylesheet or style
  attribute refers to for later visitors (cache poisoning). The default filters
  are affected. Affected: 2.13.0 and earlier. Update recommended.
