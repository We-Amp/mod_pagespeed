- **`</template>` now closes a template from inside SVG or MathML HTML content.**
  When an HTML element was left open inside SVG `<foreignObject>` or a MathML
  text integration point within a `<template>`, the `</template>` end tag did
  not close the template, so the rest of the page was parsed as template
  content and filters skipped it. The template now ends at `</template>`, as
  browsers treat it. The HTML written out is unchanged.
