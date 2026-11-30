- **A `<base>` that comes after a `<table>`, `<select>` or `<frameset>` in the
  page no longer sets the page's base URL; the base URL is treated as not
  known.** Browsers may move or drop a `<base>` after these tags, or close an
  element there that the parser keeps open, so which `<base>` they use is not
  certain. The same holds for a `<base>` followed by a `<frameset>`. Such a
  page is now handled like one with a `<base>` inside a `<noscript>`:
  relative URLs are left as written, URLs are not trimmed, URLs in CSS in the
  page are written absolute, and rule packs skip a page where such a `<base>`
  comes before the end of the head. A `<base>` that comes before any table or
  select is used as before, unless a `<frameset>` follows it.
