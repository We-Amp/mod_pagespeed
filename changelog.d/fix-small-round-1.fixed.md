- **More licence comments in CSS are kept.** A comment that starts with `/*!`, or has `@license` or `@preserve` in
  it, was lost when it stood after a function whose name only ends in `url`, after a `url(` that is never closed, or
  after a string that ends at a CR line end.
- **A `PURGE` that fails no longer answers 200.** When the purge could not be written to disk, or the HTML cache
  could not carry it out, the answer said `"success":false` but had the status 200, so a script that only looks at
  the status took it for done. The status is now 503, as it already was when the purge record is full, and the
  answer gives the reason. Answers in the admin console keep the status 200.
