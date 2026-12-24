- **A stylesheet that is loaded with `preload` and `onload` is no longer
  removed from the page.** The default filters delete preload hints for
  stylesheets and scripts, because their URLs can change. They also deleted
  `<link rel="preload" as="style" href="a.css"
  onload="this.onload=null;this.rel='stylesheet'">`, a common way to load CSS
  without blocking the page (loadCSS), so the page lost those styles. A preload
  or module preload with an `onload` attribute now stays as it is.
