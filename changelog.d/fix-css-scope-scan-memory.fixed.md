- **Lower memory use when checking very large inline styles for `@scope`.**
  The check that keeps a stylesheet with a parent-scoped `@scope` rule in
  place now uses at most 1 MiB, however large the style and however many
  comments it holds. A style that would need more is treated as having such
  a rule, so it stays where it is.
