- **Image preloads are kept, and name the optimized image.** A page's `<link
  rel="preload" as="image">` was removed when the module might give the image
  another address. It now gets the same new address as the image in the page, in
  `href` and in `imagesrcset`, so the preload and the image are one download
  (checked in Chromium, Firefox and WebKit). A preload is still removed when its
  image is not in the same part of the page (about 100 KB of HTML) or comes
  after the first 1024 image addresses, when a stylesheet may be its only user,
  when the image was put into the page itself, when it appears in several sizes,
  or when the preload has an `integrity` attribute and its address would change.
  Of the pages that React or another framework hydrates, only those of the
  Next.js App Router keep their image preloads, as described for Next.js pages.
  On the others, the module still removes preloads of images that it can
  rewrite. `PreserveSubresourceHints` works as before. With
  `ImagePreserveURLs` preloads stay as they are, unless a filter that still
  changes image addresses, such as `extend_cache_images`, is enabled by name:
  then they follow the image or are removed like on other pages. Three new
  counters show what happened: `image_preloads_kept`, `image_preloads_changed`
  and `image_preloads_removed`.
