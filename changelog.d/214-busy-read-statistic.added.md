- **Statistics for a stored page that is briefly held by another process.**
  When a lookup in the HTML cache finds the page or its Markdown copy held by
  another process for longer than it waits, the request goes to the origin, as
  before. It is now counted in `daemon_markdown_fallthrough_busy` or
  `daemon_html_fallthrough_busy`, and no longer in the counter for a copy that
  is missing (`absent`).
