- **A block-level start tag now closes an open paragraph through inline
  elements, as browsers do.** In `<p><span><div>`, the parser kept the
  paragraph and the `<span>` open around the `<div>`, so a later `</span>`
  could close an element that browsers still have open, such as an
  `<svg>`, and what followed was parsed in the wrong context, where filters
  skipped it. The `<div>` (and the other block-level elements that close a
  paragraph) now closes the `<p>` and the inline elements inside it; their
  end tags later in the page are kept as text. A formatting element such as
  `<b>` or `<a>` in between, and `<table>` in quirks mode, keep the
  paragraph open as before; where browsers have closed that paragraph, a
  later `</p>` or block start tag no longer closes the elements opened
  after it. The HTML written out is unchanged.
