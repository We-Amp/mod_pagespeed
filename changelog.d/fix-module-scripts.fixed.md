- **JavaScript module entry points no longer run twice.** `rewrite_javascript`
  and `extend_cache` renamed the `src` of `<script type="module">`. Browsers
  key modules by URL, so when a lazily loaded chunk imported the entry under
  its original name, the browser fetched and ran it a second time: apps built
  with Vite, Rollup and similar bundlers mounted twice and split their state.
  `rewrite_javascript` and `extend_cache` no longer rename external module
  scripts; inline modules are still minified. A page's own
  `<link rel=modulepreload>` for such a module is now kept: it was removed
  only because the module's URL changed, and the `Link: rel=modulepreload`
  hint that `hint_preload_subresources` sends now names the original URL.
- **`combine_javascript` no longer drops script attributes that matter.** A
  combined script was written as a bare `<script>`, so `nomodule` was lost
  (legacy bundles then ran in modern browsers as well), and `crossorigin`,
  `nonce` and most `data-*` attributes vanished from the page, breaking widgets
  and analytics that read their configuration from
  `document.currentScript.dataset`. A script carrying one of these is now
  left alone and is not combined with its neighbours. Attributes such as
  `id`, `class`, `language` and `fetchpriority`, which content management
  systems put on nearly every script, do not prevent combining.
