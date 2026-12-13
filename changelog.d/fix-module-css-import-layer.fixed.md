- **Stylesheets imported into a cascade layer are no longer lost.** With
  `inline_import_to_link` or `flatten_css_imports` enabled, an
  `@import url(...) layer;` was turned into a `<link media="layer">` or
  flattened under a "layer" media query, so its rules never applied. Such
  imports, and imports with a `supports()` condition, are now left as they
  are.
