- **CSS: combining no longer loses the first rule of a stylesheet.** When a
  stylesheet ended in a stray `;` (or in other text after its last complete
  rule, such as a `//` note), browsers dropped the first rule of the stylesheet
  that was combined after it. Such a stylesheet now stays on its own.
- CSS: an `@import` with media is no longer flattened when the imported
  stylesheet has a rule after a stray `;` or `}`. Browsers ignore that rule, but
  can apply it inside the `@media` block that flattening writes.
- CSS: joining neighbouring `@media` blocks no longer loses a rule when the first
  block ends in an at-rule without a `;`.
