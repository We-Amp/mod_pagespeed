- **CSS: a rule after a stray `;` inside a block no longer starts to apply.**
  In `@media`, `@supports`, `@layer` and `@container` blocks, most browsers
  ignore the rule after a `;`. The minifier removed the `;`, so the rule
  started to apply. The `;` and the rule after it are now written as they are in
  the original; the rules around them are still minified, and a `;` at the end
  of the block is still removed. A stylesheet in which the two cannot be kept
  together is left as it is.
