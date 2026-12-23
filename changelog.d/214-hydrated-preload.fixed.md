- **Next.js pages (App Router) no longer download a preloaded image twice.** The
  module removed the page's `<link rel="preload" as="image">` and gave the image
  an optimized address. React then added the preload again with the original
  address, so browsers fetched both files. When the image got another address,
  the preload now stays, with `media="not all"`: React finds it and adds
  nothing, and browsers fetch only what the image asks for: one download instead
  of two, checked in Chromium, Firefox and WebKit on Next.js 14 and 15. A
  preload without `href` in the body of the page is no longer removed either,
  which made hydration fail.
  As before, both files can still be fetched when the image comes more than
  about 100 KB of HTML after its preload, when that much HTML comes before the
  first `self.__next_f` script, when the preload is in a `Link` response header,
  and on pages of the Next.js Pages Router and of other React applications.
