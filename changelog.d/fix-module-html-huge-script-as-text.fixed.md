- **A very large inline script or style is no longer moved or removed apart
  from its text.** On a page where one inline script or style passes 10 MB,
  filters that remove or move such elements could separate the tag from
  its content, so that content showed as page text. A style is now served
  exactly as it came in, with the rest of the page. A script is kept with
  its text, and with defer_javascript it is still deferred, so it runs in
  page order after the scripts before it.
