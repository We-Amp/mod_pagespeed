- **HTML inside inline SVG and MathML is now read as browsers read it, or
  left as it is.** Inside the HTML part of an SVG or MathML element, such as
  `<foreignObject>`, a start tag written as `<div/>` or `<span/>` now leaves
  the element open, as browsers do (they ignore the slash on these
  elements), and the slash is written back. `<plaintext/>` stays open
  everywhere. While SVG or MathML content is open, the rest of the page is
  now served as it came in from markup that browsers may build a different
  structure from: an end tag that closes nothing, or that closes the SVG or
  MathML element through an HTML element's end tag; a start tag that
  browsers ignore or handle apart there, such as a nested `<button>`,
  `<form>` or `<table>`, or `<body>`; and an element closed by another
  tag where browsers keep it open or reopen it, such as `<b>` or `<q>` at a
  `<li>`.
  The same holds when a `<noscript>`, `<noembed>`, `<noframes>` or
  `<plaintext>` is open together with SVG or MathML. Well-formed inline
  SVG and MathML, and well-formed HTML inside `<foreignObject>`, are
  optimized as before; on pages without SVG or MathML only `<plaintext/>`
  changes.
