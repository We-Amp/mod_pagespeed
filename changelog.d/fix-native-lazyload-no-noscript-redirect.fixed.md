- With `lazyload_images` in native mode (the default for browsers that support
  `loading="lazy"`), pages no longer get the no-script fallback block that
  redirects to `?PageSpeed=noscript`. Native lazy loading needs no JavaScript;
  the block is still added for script-mode lazy loading and for other filters
  that need script.
