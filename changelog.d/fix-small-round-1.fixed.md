- **More licence comments in CSS are kept.** A comment that starts with `/*!`, or has `@license` or `@preserve` in
  it, was lost when it stood after a function whose name only ends in `url`, after a `url(` that is never closed, or
  after a string that ends at a CR line end.
