- **With `PubliclyCacheMismatchedHashesExperimental` on, an image or
  stylesheet rewritten for the client that asked (or with options taken from
  its request headers or cookies) is no longer publicly cacheable.** The
  option lets an optimized resource URL with an outdated hash be answered
  with `Cache-Control: public`. Such a URL is rebuilt for the client that
  requests it, so an outdated `.jpg` or `.png` image URL could be answered as
  WebP or AVIF, an image could be answered in the Save-Data or small-screen
  quality, and a rewritten stylesheet could point at or inline WebP or AVIF
  images. These responses were public too. With no `Vary` on the response, a
  shared cache can store it under the URL alone and hand it to clients it was
  not made for, including browsers that cannot show the format. Such a
  response is now `private` with a short lifetime, as it is without the
  option. The same goes for an image answered in a format other than the one
  its URL names. A response that is the same for every client stays public
  under the option, for example a `.jpg` image answered as JPEG at the
  regular quality to a client without WebP or AVIF support. The option is
  off by default. Sites that have it on behind a shared cache should purge
  cached `.pagespeed.ic.` and `.pagespeed.cf.` URLs after upgrading.
