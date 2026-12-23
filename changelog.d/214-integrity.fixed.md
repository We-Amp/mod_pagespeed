- Stylesheets and scripts of the site itself that a page names with an
  `integrity` hash are served with the bytes of the origin. In-place
  optimization replaced them with a minified copy, which browsers then refused;
  JavaScript modules in Firefox and first page views were hit most. The module
  now reads the hashes of `<script>` and `<link>` elements, import maps and
  `Link` response headers in every page before it sends the page, and keeps the
  list in `integrity-pins.v2` next to the file cache, shared by all processes
  of the server. Copies that an earlier version stored are not used. Files
  without a hash are optimized as before. A file that only a script names with
  a hash (`fetch()` with `integrity`), or that is named only by pages the
  module does not parse, is still optimized; exclude it with `Disallow`. A
  browser or CDN can keep a copy from before the update until its lifetime
  ends. New statistics: `integrity_pins_added`, `integrity_pins_no_room`,
  `integrity_originals_served_pinned`, `integrity_originals_served_full_bucket`,
  `integrity_originals_served_wildcard`, `integrity_full_buckets` and
  `integrity_wildcards_active`.
- The list of files with an `integrity` hash has a limit for each site: 4096
  names in one day, where a file on another host counts twice. Of a site past
  it, all stylesheets and scripts are served as the origin sends them until
  the end of the next day, and the log says so once a day with the name of the
  site; other sites of the same cache directory normally keep their own limit.
  On a server with a very large number of sites, some of them can share a
  limit, or all of them can be served this way; the log then says so. If a site
  past its limit names files of another host, all sites of the cache directory
  serve files as the origin sends them to pages of another origin in that time,
  with `Vary: Origin`. As with any file that gets its first hash, a copy that a
  browser or a CDN already holds is not affected: a CDN can hold an optimized
  file from before that time, and with `ModifyCachingHeaders off` a page that
  is kept for more than a day can outlast it. New statistics:
  `integrity_pins_over_budget`, `integrity_originals_served_over_budget`,
  `integrity_originals_served_other_origin`, `integrity_budgets_in_use` and
  `integrity_over_budget_active`.
- Stylesheets and classic scripts with an `integrity` attribute get a
  cache-extended URL whatever the lifetime of the file. Before, a file with
  more than a month of lifetime left kept its own URL, which can answer with a
  minified copy that the browser then refuses. The extended URL always has the
  bytes of the origin and stays on the origin of the page; where that is not
  possible (another host, or a stylesheet whose URLs would have to change) the
  element is left alone.
- A cache-extended URL of a file that has a long lifetime itself is answered
  with that long lifetime. It was answered with `private, max-age=300`.
