- **HTML inside inline SVG and MathML is now read as browsers read it, or
  left as it is.** Inside the HTML part of an SVG or MathML element, such as
  `<foreignObject>`, a start tag written as `<div/>` or `<span/>` now leaves
  the element open, as browsers do (they ignore the slash on these
  elements), and the slash is written back. `<plaintext/>` stays open
  everywhere. While SVG or MathML content is open, markup that browsers may
  build a different structure from is no longer optimized: from an end tag
  that closes nothing, or that closes the SVG or MathML element through an
  HTML element's end tag, from a start tag that browsers ignore or handle
  apart there (such as a nested `<button>`, `<form>` or `<table>`, or
  `<body>`), from a formatting element such as `<b>` closed by another tag,
  and from a `<noscript>`, `<noembed>`, `<noframes>` or `<plaintext>` open
  together with SVG or MathML, the rest of the page is served as it came
  in. Well-formed inline SVG and MathML, including HTML inside
  `<foreignObject>`, are optimized as before, and pages without them are
  not affected.
