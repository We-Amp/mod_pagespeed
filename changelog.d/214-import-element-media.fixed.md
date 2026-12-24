- **CSS: imported rules follow the `media` of the `<link>` or `<style>`
  again.** When an `@import` was replaced with the imported rules, these also
  got the `media` value of the element. With
  `<link rel="stylesheet" media="print" onload="this.media='all'">` they stayed
  print-only, with a media query such as `screen and (min-width: 768px)` they
  never applied, and a stylesheet used twice with different `media` could get
  the result of the other one. The value now stays on the element only; the
  media of the `@import` itself are kept as before.
