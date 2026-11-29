- **Scripts, images and iframes inside `<template>` and declarative shadow DOM
  are left as they are.** `combine_javascript` no longer combines a script
  inside a `<template>` (including `<template shadowrootmode>`) with page
  scripts or across a template. `defer_javascript` no longer defers scripts or
  rewrites `onload` handlers inside templates. `lazyload_images` (in both
  modes), `dedup_inlined_images`, `defer_iframe` and `inline_preview_images`
  leave images and iframes inside templates untouched. None of these filters
  inserts its helper script inside a template any more: before, a helper
  placed in a plain template never ran, which could stop the feature from
  working for the whole page. Content outside templates is optimized as
  before. Scripts in a declarative shadow root run while the page is parsed,
  so with `defer_javascript` they now run before the page's deferred scripts;
  such a script must not depend on a deferred script. (#1014)
