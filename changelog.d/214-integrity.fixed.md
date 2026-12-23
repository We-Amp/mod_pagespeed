- Stylesheets and scripts of the site itself that a page names with an
  `integrity` hash are served with the bytes of the origin. In-place
  optimization replaced them with a minified copy, which browsers then refused;
  JavaScript modules in Firefox and first page views were hit most. The module
  now reads the hashes of `<script>` and `<link>` elements, import maps and
  `Link` response headers in every page before it sends the page, and keeps the
  list in `integrity-pins.v1` next to the file cache, shared by all processes
  of the server. Copies that an earlier version stored are not used. Files
  without a hash are optimized as before. A file that only a script names with
  a hash (`fetch()` with `integrity`), or that is named only by pages the
  module does not parse, is still optimized; exclude it with `Disallow`. A
  browser or CDN can keep a copy from before the update until its lifetime
  ends. New statistics: `integrity_pins_added`, `integrity_pins_no_room`,
  `integrity_originals_served_pinned`, `integrity_originals_served_full_bucket`,
  `integrity_originals_served_wildcard`, `integrity_full_buckets` and
  `integrity_wildcards_active`.
- Stylesheets and classic scripts with an `integrity` attribute get a
  cache-extended URL whatever the lifetime of the file. Before, a file with
  more than a month of lifetime left kept its own URL, which can answer with a
  minified copy that the browser then refuses. The extended URL always has the
  bytes of the origin and stays on the origin of the page; where that is not
  possible (another host, or a stylesheet whose URLs would have to change) the
  element is left alone.
- A cache-extended URL of a file that has a long lifetime itself is answered
  with that long lifetime. It was answered with `private, max-age=300`.
