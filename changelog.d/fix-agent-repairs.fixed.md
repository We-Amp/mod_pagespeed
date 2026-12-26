- **Google's URL inspection tool gets the page Googlebot gets.** `Google-InspectionTool`, the fetcher behind the
  URL inspection and rich results tests, was not recognised as a crawler. With `defer_javascript` or
  `lazyload_images` on it was given deferred scripts and lazily loaded images, so the tools showed something else
  than what Googlebot sees. It is now treated as a crawler.
- **nginx: compressed Markdown copies are read off the event thread.** A Markdown answer sent as br or gzip had
  its compressed copy read from the cache while the answer was finished, on the event thread, where a slow read
  holds up the other requests of that worker process. It is now read with the page, before that step.
- **A Web Bot Auth key file that could not be read for a moment is read again after a few seconds.** Before, its
  keys stayed unavailable until the file changed or the server restarted.
- **A Web Bot Auth signature without the optional `alg` parameter (RFC 9421) is verified instead of being treated
  as malformed.** A signature that names another algorithm than Ed25519 is still refused.
- **When the host of a key directory has several addresses, one to which no connection can be made no longer uses
  up the whole fetch time.** The other addresses are tried within the same time limit. Connecting to each address
  has to fit in its share of that time. Each address gets at least about half a second to connect, so with many
  addresses not all may be tried within the time limit.
- **After a failed key-directory fetch the next attempt comes after 30 to 60 seconds.** Further attempts follow at
  doubling intervals up to the refresh interval. Before, the next attempt came a whole refresh interval later.
- **nginx: after a reload that changes where the Web Bot Auth counter file lives, requests are counted in the new
  file.** Before, counting went on in the old file until nginx was restarted.
