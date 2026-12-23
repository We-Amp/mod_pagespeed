- **`prioritize_critical_css` handles stylesheets that declare no character
  set.** On a UTF-8 page, one non-ASCII character in the critical rules of such
  a stylesheet, for example an arrow in a `content:` value, no longer keeps its
  critical rules from being inlined. The stylesheet has the page's character
  set, as in browsers. On pages in another character set it is left as it is.
- **The debug filter says why critical CSS was not inlined** for a stylesheet:
  its character set, an import, an `@scope` rule without a scope start, or
  nearly all of it being critical.
- **A stylesheet with a byte order mark has the character set that the mark
  names**, also when its `Content-Type` header names another one, as in
  browsers. `inline_css` and `prioritize_critical_css` no longer inline
  such a stylesheet into a page in the header's character set, where its
  non-ASCII characters came out garbled.
- **Apache: `?PageSpeedFilters=+debug` shows the critical images and critical
  CSS data of the page itself.** Such a view used its own, usually empty,
  record and reported that no data was available.
- **Envoy: pages no longer carry the script that measures critical CSS.** Envoy
  has no handler for its reports, so they went to the origin server and
  `prioritize_critical_css` never got any data.
- **Reports from browsers are no longer lost on busy pages.** A page view that
  was under way when a browser's report on critical CSS or critical images was
  stored could undo it, and reports of the two kinds could undo each other.
- **Crawlers and monitors no longer keep a page from being measured.** After six
  page views without a report from a browser, a page was asked to measure its
  critical CSS and images only every 500 seconds. Page views that look like a
  browser opening the page are now timed separately from all others. While no
  reports arrive, the interval grows step by step, to a minute for browsers and
  to 500 seconds for others. Known crawlers and pages fetched in advance are
  not asked. On a page that is measured well, browsers and other clients are
  now each asked once per interval, so the script and a cache write can occur
  up to twice as often as before. On a page that no browser ever reports on,
  for example because a firewall blocks the reports, the script is now added to
  about one page view a minute; a larger `BeaconReinstrumentTimeSec` makes that
  rarer, and turning `prioritize_critical_css` off stops it for critical CSS.
