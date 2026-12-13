- **Pages with one very large inline script, style, comment or attribute
  are no longer served cut off.** When a single token in an HTML page
  (for example an inline script or a `data:` URI) grew past 10 MB, the
  rest of the page was dropped and closing tags were added after the first
  10 MB. The page is now served whole: from that token on it is passed
  through unchanged and unoptimized.
