- **Stylesheets inside `<template>` and declarative shadow DOM stay where they
  are.** `move_css_to_head` and `move_css_above_scripts` no longer move a
  `<style>` or `<link rel="stylesheet">` out of a `<template>` (including
  `<template shadowrootmode>`), and no longer use a `<script>` or `</head>`
  inside one as the place to move page styles to. `combine_css` does not
  combine a stylesheet inside a template with others, `prioritize_critical_css`
  leaves stylesheets inside templates alone, and `combine_heads` no longer
  merges a `<head>` found inside a template into the page's head. Styles
  outside templates are optimized as before. (#1013)
