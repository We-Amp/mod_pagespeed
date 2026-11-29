- **HTML inside inline SVG and MathML is now read as browsers read it in
  more cases.** Inside the HTML part of an SVG or MathML element, such as
  `<foreignObject>`, a start tag written as `<div/>` or `<span/>` now leaves
  the element open, as browsers do (they ignore the slash on these
  elements), and the slash is written back. `<plaintext/>` stays open
  everywhere. There, an end tag that browsers ignore because a block
  element is open in between, such as `</span>` in `<span><div></span>`,
  now stays text instead of closing the `<div>`. Where an end tag could
  still close different elements in browsers and here (one that browsers
  would match to an element the parser closed early, or a formatting
  element such as `<b>` that browsers reopen), the rest of the page from
  that point is served unoptimized instead of being optimized with the
  wrong structure. The HTML written out is otherwise unchanged.
