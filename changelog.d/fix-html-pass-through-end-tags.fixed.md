- **Pages longer than the parse limit no longer get extra end tags at the end.**
  The part of a page past the parse limit is written out as it came in. When a
  filter added content at the end of such a page, end tags for the elements
  that were open where that part began were written before the added content,
  although the page's own end tags were already in it. They are no longer
  written.
