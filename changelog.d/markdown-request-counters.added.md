- **Markdown requests are counted by outcome.** Six new statistics show what
  happened to each `GET` that prefers Markdown, sends no `If-None-Match` or
  `If-Modified-Since`, and reaches the Markdown serve path (the serve-variants
  docs list the requests that are not counted):
  `daemon_markdown_unconditional_hit` (the Markdown copy
  was sent), `_miss_no_copy` (the page is stored but has no Markdown copy yet),
  `_miss_no_page` (no servable stored page), `_miss_stale_page` (the stored
  page is stale), `_excluded` (the request or configuration rules Markdown
  out) and `_unmapped`, which should stay at zero. The admin console's HTML
  cache panel shows them with the share of requests answered in Markdown.
  Nothing that is served changes.
