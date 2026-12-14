- **Stylesheets imported into a cascade layer are no longer lost.** With
  `inline_import_to_link` or `flatten_css_imports` enabled, an
  `@import url(...) layer;` was turned into a `<link media="layer">` or
  flattened under a "layer" media query, so its rules never applied. Such
  imports, and imports with a `supports()` condition, are now left as they
  are.
- **`inline_css` no longer turns on disabled stylesheets.** A
  `<link rel="stylesheet" disabled>`, such as a theme or dark-mode sheet a
  script enables later, was inlined into a `<style>` element, which has no
  disabled state, so its rules always applied. Such links are now left as
  they are.
